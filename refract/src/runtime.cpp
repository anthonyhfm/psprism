#include <refract/refract.hpp>
#include <refract/psp_sdk_stubs.hpp>

#include "host/host.hpp"
#include "host/filesystem.hpp"
#include "ge/ge_backend.hpp"
#include "ge/ge_interpreter.hpp"
#include "ge/ge_scheduler.hpp"
#include "ge/ge_state.hpp"
#include "ge/ge_vertex_decoder.hpp"
#ifdef __3DS__
#include "ge/ge_vertex_profile.hpp"
#include "ge/ge_n3ds_vertices.hpp"
#include "ge/ge_list_probe.hpp"
#include "host/n3ds/frame_profile.hpp"
#include "host/n3ds/lower_screen.hpp"
#endif
#include "../third_party/at3_standalone/at3_decoders.h"
#include "stubs/io/devctl_state.hpp"
#include "stubs/io/io_state.hpp"
#include "stubs/io/disc_index.hpp"
#include "stubs/kernel/mailbox_state.hpp"
#include "stubs/mpeg/mpeg_state.hpp"
#include "utility_data.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace refract {
namespace {

constexpr std::uint32_t unimplemented = 0x8002013aU;
constexpr std::uint32_t io_error = 0x80010005U;
constexpr std::uint32_t wait_timeout = 0x800201a8U;
constexpr std::uint32_t semaphore_zero = 0x800201adU;
constexpr std::uint32_t event_flag_condition = 0x800201afU;
constexpr std::uint32_t unknown_mailbox = 0x8002019bU;
constexpr std::uint32_t mailbox_no_message = 0x800201b2U;
constexpr std::uint32_t wait_deleted = 0x800201b5U;
constexpr std::uint32_t out_of_memory = 0x80020190U;
constexpr std::uint32_t utility_busy = 0x80110001U;
constexpr std::uint32_t utility_cancelled = 0x80110302U;
constexpr std::uint32_t return_address = 0xfffffff0U;
constexpr std::uint32_t initial_thread_stack_size = 0x40000U;

thread_local int current_thread_id = 1;
thread_local bool guest_execution_locked = false;
// The PSP cannot context-switch normal guest threads while CPU interrupts are
// suspended.  Keep the state with the host thread that owns each guest
// context so import-boundary scheduling cannot split an interrupt-protected
// critical section.
thread_local bool guest_interrupts_enabled = true;

#ifdef __3DS__
bool trace_guest_imports{};
struct ImportProbe {
  std::atomic<int> uid{};
  std::atomic<const char*> name{};
  std::atomic<bool> in_import{};
  std::atomic<std::uint32_t> pc{}, ra{}, arg{};
};
std::array<ImportProbe, 64> import_probes;

struct ScopedImportProbe {
  ImportProbe* probe{};
  bool prior_in_import{};
  const char* prior_name{};
  std::uint32_t prior_pc{}, prior_ra{}, prior_arg{};

  ScopedImportProbe(const char* name, const psprecomp::State& cpu) {
    if (!trace_guest_imports)
      return;
    probe = &import_probes[static_cast<unsigned>(current_thread_id) %
                           import_probes.size()];
    probe->uid = current_thread_id;
    prior_in_import = probe->in_import.load(std::memory_order_relaxed);
    prior_name = probe->name.exchange(name, std::memory_order_relaxed);
    prior_pc = probe->pc.exchange(cpu.pc, std::memory_order_relaxed);
    prior_ra = probe->ra.exchange(cpu.gpr[31], std::memory_order_relaxed);
    prior_arg = probe->arg.exchange(cpu.gpr[4], std::memory_order_relaxed);
    probe->in_import = true;
  }

  ~ScopedImportProbe() {
    if (!probe)
      return;
    if (prior_in_import) {
      probe->name = prior_name;
      probe->pc = prior_pc;
      probe->ra = prior_ra;
      probe->arg = prior_arg;
    }
    probe->in_import = prior_in_import;
  }
};
#endif

std::uint32_t align_up(std::uint32_t value, std::uint32_t alignment) {
  return (value + alignment - 1U) & ~(alignment - 1U);
}

template <typename T>
T* guest_pointer(psprecomp::State& state, std::uint32_t address) {
  return reinterpret_cast<T*>(
      psprecomp::mapped_address(state, address, sizeof(T)));
}

char* guest_string(psprecomp::State& state, std::uint32_t address) {
  address = psprecomp::canonical_address(address);
  if (address < state.memory_base) {
    return nullptr;
  }
  const auto offset = static_cast<std::size_t>(address - state.memory_base);
  if (offset >= state.memory_size ||
      std::memchr(state.memory + offset, 0, state.memory_size - offset) ==
          nullptr) {
    return nullptr;
  }
  return reinterpret_cast<char*>(state.memory + offset);
}

bool is_one_of(std::string_view value,
               std::initializer_list<std::string_view> choices) {
  for (const auto choice : choices) {
    if (value == choice) {
      return true;
    }
  }
  return false;
}

int host_open_flags(std::uint32_t flags) {
  int result = O_RDONLY;
  if ((flags & 3U) == 2U)
    result = O_WRONLY;
  if ((flags & 3U) == 3U)
    result = O_RDWR;
  if ((flags & 0x0100U) != 0)
    result |= O_APPEND;
  if ((flags & 0x0200U) != 0)
    result |= O_CREAT;
  if ((flags & 0x0400U) != 0)
    result |= O_TRUNC;
  return result;
}

float float24(std::uint32_t value) {
  return std::bit_cast<float>((value & 0x00ffffffU) << 8U);
}

void transform43(const std::array<float, 12>& matrix, const float input[3],
                 float output[3]) {
  output[0] = matrix[0] * input[0] + matrix[3] * input[1] +
              matrix[6] * input[2] + matrix[9];
  output[1] = matrix[1] * input[0] + matrix[4] * input[1] +
              matrix[7] * input[2] + matrix[10];
  output[2] = matrix[2] * input[0] + matrix[5] * input[1] +
              matrix[8] * input[2] + matrix[11];
}

void transform_normal43(const std::array<float, 12>& matrix,
                        const float input[3], float output[3]) {
  output[0] = matrix[0] * input[0] + matrix[3] * input[1] +
              matrix[6] * input[2];
  output[1] = matrix[1] * input[0] + matrix[4] * input[1] +
              matrix[7] * input[2];
  output[2] = matrix[2] * input[0] + matrix[5] * input[1] +
              matrix[8] * input[2];
}

void normalize3(float value[3]) {
  const auto length = std::sqrt(value[0] * value[0] + value[1] * value[1] +
                                value[2] * value[2]);
  if (length > 0.0F) {
    value[0] /= length;
    value[1] /= length;
    value[2] /= length;
  }
}

void transform44(const std::array<float, 16>& matrix, const float input[3],
                 float output[4]) {
  output[0] = matrix[0] * input[0] + matrix[4] * input[1] +
              matrix[8] * input[2] + matrix[12];
  output[1] = matrix[1] * input[0] + matrix[5] * input[1] +
              matrix[9] * input[2] + matrix[13];
  output[2] = matrix[2] * input[0] + matrix[6] * input[1] +
              matrix[10] * input[2] + matrix[14];
  output[3] = matrix[3] * input[0] + matrix[7] * input[1] +
              matrix[11] * input[2] + matrix[15];
}
 
#ifdef __3DS__
// Compose the GE transforms once per draw. PICA applies these rows to each
// vertex and clamps projected depth before its own clipping stage.
host::GeometryTransform ge_position_transform(
    const ge::State& graphics, std::uint32_t width, std::uint32_t height,
    bool through) {
  host::GeometryTransform result;
  auto& rows = result.rows;
  if (through) {
    rows = {2.0F / width, 0, 0, -1, 0, -2.0F / height, 0, 1,
            0, 0, 1.0F / 65535.0F, 0, 0, 0, 0, 1};
    return result;
  }
  result.clamp_depth = true;
  const auto& c = graphics.commands;
  const auto x_scale = 2.0F * float24(c[0x42]) / width;
  const auto y_scale = -2.0F * float24(c[0x43]) / height;
  const auto x_bias =
      2.0F * (float24(c[0x45]) - float(c[0x4c] & 0xffffU) / 16.0F) / width - 1;
  const auto y_bias =
      1 - 2.0F * (float24(c[0x46]) - float(c[0x4d] & 0xffffU) / 16.0F) / height;
  const auto z_scale = float24(c[0x44]) / 65535.0F;
  const auto z_bias = float24(c[0x47]) / 65535.0F;
  for (unsigned column = 0; column < 4; ++column) {
    const auto* world = graphics.world_matrix.data() + column * 3;
    float view[3]{};
    transform_normal43(graphics.view_matrix, world, view);
    if (column == 3)
      for (unsigned row = 0; row < 3; ++row)
        view[row] += graphics.view_matrix[9 + row];
    float clip[4]{};
    for (unsigned row = 0; row < 4; ++row) {
      for (unsigned k = 0; k < 3; ++k)
        clip[row] += graphics.projection_matrix[row + k * 4] * view[k];
      if (column == 3)
        clip[row] += graphics.projection_matrix[row + 12];
    }
    rows[column] = x_scale * clip[0] + x_bias * clip[3];
    rows[4 + column] = y_scale * clip[1] + y_bias * clip[3];
    rows[8 + column] = z_scale * clip[2] + z_bias * clip[3];
    rows[12 + column] = clip[3];
  }
  return result;
}
#endif

using ge::DecodedTexture;

std::uint32_t decode_16bit_color(std::uint16_t packed,
                                 std::uint32_t format) {
  const auto expand_4 = [](std::uint32_t value) { return value * 17U; };
  const auto expand_5 = [](std::uint32_t value) {
    return (value << 3U) | (value >> 2U);
  };
  const auto expand_6 = [](std::uint32_t value) {
    return (value << 2U) | (value >> 4U);
  };
  if (format == 0U) {
    return expand_5(packed & 31U) |
           (expand_6((packed >> 5U) & 63U) << 8U) |
           (expand_5((packed >> 11U) & 31U) << 16U) | 0xff000000U;
  }
  if (format == 1U) {
    return expand_5(packed & 31U) |
           (expand_5((packed >> 5U) & 31U) << 8U) |
           (expand_5((packed >> 10U) & 31U) << 16U) |
           ((packed & 0x8000U) != 0 ? 0xff000000U : 0U);
  }
  return expand_4(packed & 15U) |
         (expand_4((packed >> 4U) & 15U) << 8U) |
         (expand_4((packed >> 8U) & 15U) << 16U) |
         (expand_4((packed >> 12U) & 15U) << 24U);
}

std::uint32_t decode_dxt_color(const std::uint8_t* block, std::uint32_t x,
                               std::uint32_t y, bool dxt1_alpha) {
  std::uint16_t first{};
  std::uint16_t second{};
  std::memcpy(&first, block + 4U, sizeof(first));
  std::memcpy(&second, block + 6U, sizeof(second));
  const auto expand = [](std::uint16_t color) {
    return std::array<std::uint32_t, 3>{
        (color >> 8U) & 0xf8U, (color >> 3U) & 0xfcU,
        (color << 3U) & 0xf8U};
  };
  const auto first_rgb = expand(first);
  const auto second_rgb = expand(second);
  const auto index = (block[y] >> (x * 2U)) & 3U;
  std::array<std::uint32_t, 3> rgb{};
  std::uint32_t alpha = 0xffU;
  if (index == 0U) {
    rgb = first_rgb;
  } else if (index == 1U) {
    rgb = second_rgb;
  } else if (first > second) {
    const auto first_weight = index == 2U ? 2U : 1U;
    const auto second_weight = 3U - first_weight;
    for (std::size_t component = 0; component < rgb.size(); ++component)
      rgb[component] =
          (first_rgb[component] * first_weight +
           second_rgb[component] * second_weight) /
          3U;
  } else if (index == 2U) {
    for (std::size_t component = 0; component < rgb.size(); ++component)
      rgb[component] = (first_rgb[component] + second_rgb[component]) / 2U;
  } else {
    alpha = dxt1_alpha ? 0U : 0xffU;
  }
  return rgb[0] | (rgb[1] << 8U) | (rgb[2] << 16U) | (alpha << 24U);
}

std::uint32_t decode_dxt_texel(const std::uint8_t* block,
                               std::uint32_t format, std::uint32_t x,
                               std::uint32_t y) {
  auto color = decode_dxt_color(block, x, y, format == 8U);
  if (format == 8U) return color;
  color &= 0x00ffffffU;
  if (format == 9U) {
    std::uint16_t alpha_line{};
    std::memcpy(&alpha_line, block + 8U + y * 2U, sizeof(alpha_line));
    const auto alpha = (alpha_line >> (x * 4U)) & 0xfU;
    return color | (alpha * 17U << 24U);
  }
  std::uint64_t alpha_indices{};
  for (std::size_t byte = 0; byte < 6U; ++byte)
    alpha_indices |= static_cast<std::uint64_t>(block[8U + byte]) << (byte * 8U);
  const std::uint32_t first_alpha = block[14U];
  const std::uint32_t second_alpha = block[15U];
  const auto index =
      static_cast<std::uint32_t>((alpha_indices >> ((y * 4U + x) * 3U)) & 7U);
  std::uint32_t alpha{};
  if (index == 0U) {
    alpha = first_alpha;
  } else if (index == 1U) {
    alpha = second_alpha;
  } else if (first_alpha > second_alpha) {
    alpha = ((8U - index) * first_alpha +
             (index - 1U) * second_alpha) /
            7U;
  } else if (index < 6U) {
    alpha = ((6U - index) * first_alpha +
             (index - 1U) * second_alpha) /
            5U;
  } else {
    alpha = index == 6U ? 0U : 0xffU;
  }
  return color | (alpha << 24U);
}

DecodedTexture decode_texture(
    psprecomp::State& state,
    const std::array<std::uint32_t, 256>& commands,
    const std::array<std::uint8_t, 1024>& clut,
    ge::DecodedTextureCache* cache = nullptr) {
  DecodedTexture result;
  result.format = commands[0xc3U] & 0xfU;
  const auto maximum_level = (commands[0xc2U] >> 16U) & 7U;
  const auto level_mode = commands[0xc8U] & 3U;
  const auto signed_bias = static_cast<std::int8_t>(commands[0xc8U] >> 16U);
  result.mipmap_level =
      level_mode == 1U || level_mode == 3U
          ? std::min<std::uint32_t>(
                maximum_level,
                static_cast<std::uint32_t>(std::max<int>(signed_bias, 0) /
                                           16))
          : 0U;
  const auto address_command = 0xa0U + result.mipmap_level;
  const auto width_command = 0xa8U + result.mipmap_level;
  const auto size_command = 0xb8U + result.mipmap_level;
  result.address = (commands[address_command] & 0x00fffff0U) |
                   ((commands[width_command] << 8U) & 0x0f000000U);
  if ((commands[0x1eU] & 1U) == 0 ||
      (result.format > 10U))
    return result;
  result.width = 1U << (commands[size_command] & 0xfU);
  result.height = 1U << ((commands[size_command] >> 8U) & 0xfU);
  result.buffer_width = commands[width_command] & 0x3ffU;
  if (result.width == 0 || result.height == 0 || result.buffer_width == 0 ||
      result.width > 1024U || result.height > 1024U)
    return {};
  const auto compressed = result.format >= 8U;
  const auto block_bytes = result.format == 8U ? 8U : 16U;
  const auto texel_bytes = result.format == 3U || result.format == 7U ? 4U
                           : result.format < 3U || result.format == 6U ? 2U
                                                                      : 1U;
  const auto row_bytes = compressed
                             ? ((result.buffer_width + 3U) / 4U) * block_bytes
                         : result.format == 4U
                             ? (result.buffer_width + 1U) / 2U
                             : result.buffer_width * texel_bytes;
  const auto blocks_per_row = (row_bytes + 15U) / 16U;
  const auto swizzled = (commands[0xc2U] & 1U) != 0;
  const auto texel_offset = [&](std::uint32_t x, std::uint32_t y) {
    const auto byte_x = result.format == 4U ? x / 2U : x * texel_bytes;
    return swizzled
               ? ((y / 8U) * blocks_per_row + byte_x / 16U) * 128U +
                     (y & 7U) * 16U + (byte_x & 15U)
               : y * row_bytes + byte_x;
  };
  const auto block_offset = [&](std::uint32_t x, std::uint32_t y) {
    return (y / 4U) * row_bytes + (x / 4U) * block_bytes;
  };
  const auto last_x = result.width - 1U;
  const auto last_y = result.height - 1U;
  const auto source_size = compressed
                               ? block_offset(last_x, last_y) + block_bytes
                               : texel_offset(last_x, last_y) + texel_bytes;
  const auto* source =
      psprecomp::mapped_address(state, result.address, source_size);
  if (source == nullptr)
    return {};
  const std::uint8_t* palette{};
  auto palette_format = commands[0xc5U] & 3U;
  if (result.format >= 4U && result.format <= 7U) {
    palette = clut.data();
  }
  const auto shift = (commands[0xc5U] >> 2U) & 0x1fU;
  const auto mask = (commands[0xc5U] >> 8U) & 0xffU;
  const auto start = ((commands[0xc5U] >> 16U) & 0x1fU) << 4U;
  const ge::TextureKey key{result.address, result.format, result.width,
                           result.height, result.buffer_width,
                           result.mipmap_level, swizzled,
                           palette ? commands[0xc5U] : 0U};
  const std::span source_bytes(source, source_size);
  const auto palette_bytes =
      ge::texture_palette_bytes(clut, result.format, commands[0xc5U]);
  if (cache) {
    if (const auto* cached = cache->find(key, source_bytes, palette_bytes))
      return *cached;
  }
  result.pixels = std::make_shared<std::vector<std::uint8_t>>(
      static_cast<std::size_t>(result.width) * result.height * 4U);
  for (std::uint32_t y = 0; y < result.height; ++y) {
    for (std::uint32_t x = 0; x < result.width; ++x) {
      std::uint32_t color{};
      const auto source_offset = texel_offset(x, y);
      if (compressed) {
        color = decode_dxt_texel(source + block_offset(x, y), result.format,
                                 x & 3U, y & 3U);
      } else if (result.format == 3U) {
        std::memcpy(&color, source + source_offset, sizeof(color));
      } else if (result.format < 3U) {
        std::uint16_t packed{};
        std::memcpy(&packed, source + source_offset, sizeof(packed));
        color = decode_16bit_color(packed, result.format);
      } else {
        std::uint32_t palette_source{};
        if (result.format == 4U || result.format == 5U) {
          palette_source = source[source_offset];
        } else if (result.format == 6U) {
          std::uint16_t value{};
          std::memcpy(&value, source + source_offset, sizeof(value));
          palette_source = value;
        } else {
          std::memcpy(&palette_source, source + source_offset,
                      sizeof(palette_source));
        }
        if (result.format == 4U)
          palette_source =
              x % 2U == 0 ? palette_source & 15U : palette_source >> 4U;
        const auto palette_limit = palette_format == 3U ? 0xffU : 0x1ffU;
        const auto palette_index =
            (((palette_source >> shift) & mask) | start) & palette_limit;
        if (palette_format == 3U) {
          std::memcpy(&color, palette + palette_index * 4U, sizeof(color));
        } else {
          std::uint16_t packed{};
          std::memcpy(&packed, palette + palette_index * 2U, sizeof(packed));
          color = decode_16bit_color(packed, palette_format);
        }
      }
      const auto output = (static_cast<std::size_t>(y) * result.width + x) * 4U;
      (*result.pixels)[output] = static_cast<std::uint8_t>(color);
      (*result.pixels)[output + 1U] = static_cast<std::uint8_t>(color >> 8U);
      (*result.pixels)[output + 2U] = static_cast<std::uint8_t>(color >> 16U);
      (*result.pixels)[output + 3U] =
          static_cast<std::uint8_t>(color >> 24U);
    }
  }
  result.content_hash = ge::content_hash(*result.pixels);
  if (cache)
    cache->insert(key, result, source_bytes, palette_bytes);
  return result;
}

struct UtilityText {
  const char* load;
  const char* save;
  const char* remove;
  const char* message;
  const char* keyboard;
  const char* accept;
  const char* back;
  const char* yes;
  const char* no;
  const char* empty;
  struct {
    const char* load;
    const char* save;
    const char* remove;
    const char* overwrite;
    const char* no_data;
  } actions;
};

UtilityText utility_text(std::uint32_t language) {
  static constexpr UtilityText translations[] = {
      {"セーブデータをロード", "セーブデータを保存", "セーブデータを削除",
       "メッセージ", "文字入力", "決定", "戻る", "はい", "いいえ", "空きスロット",
       {"ロード", "保存", "削除", "上書き", "セーブデータがありません"}},
      {"Load saved data", "Save data", "Delete saved data", "Message",
       "Text input", "OK", "Back", "Yes", "No", "Empty slot",
       {"Load", "Save", "Delete", "Overwrite", "No saved data"}},
      {"Charger les données", "Sauvegarder", "Supprimer la sauvegarde",
       "Message", "Saisie de texte", "OK", "Retour", "Oui", "Non", "Emplacement vide",
       {"Charger", "Sauvegarder", "Supprimer", "Écraser", "Aucune sauvegarde"}},
      {"Cargar datos", "Guardar datos", "Eliminar datos", "Mensaje",
       "Entrada de texto", "Aceptar", "Atrás", "Sí", "No", "Ranura vacía",
       {"Cargar", "Guardar", "Eliminar", "Sobrescribir", "No hay datos guardados"}},
      {"Spielstand laden", "Spielstand speichern", "Spielstand löschen",
       "Meldung", "Texteingabe", "OK", "Zurück", "Ja", "Nein", "Leerer Speicherplatz",
       {"Laden", "Speichern", "Löschen", "Überschreiben", "Keine Spielstände"}},
      {"Carica dati", "Salva dati", "Elimina dati", "Messaggio",
       "Inserimento testo", "OK", "Indietro", "Sì", "No", "Slot vuoto",
       {"Carica", "Salva", "Elimina", "Sovrascrivi", "Nessun dato salvato"}},
      {"Gegevens laden", "Gegevens opslaan", "Gegevens verwijderen",
       "Bericht", "Tekstinvoer", "OK", "Terug", "Ja", "Nee", "Leeg slot",
       {"Laden", "Opslaan", "Verwijderen", "Overschrijven", "Geen opgeslagen gegevens"}},
      {"Carregar dados", "Guardar dados", "Eliminar dados", "Mensagem",
       "Introdução de texto", "OK", "Voltar", "Sim", "Não", "Espaço vazio",
       {"Carregar", "Guardar", "Eliminar", "Substituir", "Sem dados guardados"}},
      {"Загрузить данные", "Сохранить данные", "Удалить данные", "Сообщение",
       "Ввод текста", "ОК", "Назад", "Да", "Нет", "Пустая ячейка",
       {"Загрузить", "Сохранить", "Удалить", "Перезаписать", "Нет сохранённых данных"}},
      {"저장 데이터 불러오기", "데이터 저장", "저장 데이터 삭제", "메시지",
       "문자 입력", "확인", "뒤로", "예", "아니요", "빈 슬롯",
       {"불러오기", "저장", "삭제", "덮어쓰기", "저장 데이터가 없습니다"}},
      {"載入保存資料", "保存資料", "刪除保存資料", "訊息", "文字輸入",
       "確定", "返回", "是", "否", "空白欄位",
       {"載入", "保存", "刪除", "覆寫", "沒有保存資料"}},
      {"载入保存数据", "保存数据", "删除保存数据", "消息", "文字输入",
       "确定", "返回", "是", "否", "空白栏位",
       {"载入", "保存", "删除", "覆盖", "没有保存数据"}},
  };
  return translations[language < std::size(translations) ? language : 1U];
}

std::string fixed_string(const std::uint8_t* value, std::size_t size) {
  const auto* end = static_cast<const std::uint8_t*>(
      std::memchr(value, 0, size));
  return std::string(reinterpret_cast<const char*>(value),
                     end == nullptr ? size
                                    : static_cast<std::size_t>(end - value));
}

bool savedata_component(std::string_view value) {
  return !value.empty() && value != "." && value != ".." &&
         value.find_first_of("/\\") == std::string_view::npos;
}

bool savedata_slot(std::string_view name, bool full_name = false) {
  // LISTALLDELETE can enumerate the full gameName + saveName directory.
  // Never offer a truncated name or an unfinished write as a separate slot.
  return name.size() <= (full_name ? 33U : 20U) && savedata_component(name) &&
         !name.ends_with(".refract.tmp") && !name.ends_with(".refract.backup");
}

std::u16string guest_utf16(psprecomp::State& state, std::uint32_t address,
                           std::size_t maximum = 4096U) {
  std::u16string result;
  if (address == 0) return result;
  for (std::size_t index = 0; index < maximum; ++index) {
    const auto* value = psprecomp::mapped_address(
        state, address + static_cast<std::uint32_t>(index * 2U), 2U);
    if (value == nullptr) return {};
    std::uint16_t character{};
    std::memcpy(&character, value, sizeof(character));
    if (character == 0) break;
    result.push_back(static_cast<char16_t>(character));
  }
  return result;
}

std::string utf16_to_utf8(std::u16string_view value) {
  std::string result;
  for (std::size_t index = 0; index < value.size(); ++index) {
    std::uint32_t character = value[index];
    if (character >= 0xd800U && character <= 0xdbffU &&
        index + 1U < value.size()) {
      const auto low = static_cast<std::uint32_t>(value[index + 1U]);
      if (low >= 0xdc00U && low <= 0xdfffU) {
        character = 0x10000U + ((character - 0xd800U) << 10U) +
                    (low - 0xdc00U);
        ++index;
      }
    }
    if (character <= 0x7fU) {
      result.push_back(static_cast<char>(character));
    } else if (character <= 0x7ffU) {
      result.push_back(static_cast<char>(0xc0U | (character >> 6U)));
      result.push_back(static_cast<char>(0x80U | (character & 0x3fU)));
    } else if (character <= 0xffffU) {
      result.push_back(static_cast<char>(0xe0U | (character >> 12U)));
      result.push_back(static_cast<char>(0x80U | ((character >> 6U) & 0x3fU)));
      result.push_back(static_cast<char>(0x80U | (character & 0x3fU)));
    } else {
      result.push_back(static_cast<char>(0xf0U | (character >> 18U)));
      result.push_back(static_cast<char>(0x80U | ((character >> 12U) & 0x3fU)));
      result.push_back(static_cast<char>(0x80U | ((character >> 6U) & 0x3fU)));
      result.push_back(static_cast<char>(0x80U | (character & 0x3fU)));
    }
  }
  return result;
}

std::vector<std::uint8_t> read_binary_file(const std::filesystem::path& path,
                                           std::size_t maximum = 16U << 20U) {
  std::error_code error;
  const auto size = std::filesystem::file_size(path, error);
  if (error || size > maximum) return {};
  std::vector<std::uint8_t> result(static_cast<std::size_t>(size));
  std::ifstream input(path, std::ios::binary);
  if (!result.empty())
    input.read(reinterpret_cast<char*>(result.data()), result.size());
  return input ? result : std::vector<std::uint8_t>{};
}

std::string file_timestamp(const std::filesystem::path& path) {
  std::error_code error;
  const auto file_time = std::filesystem::last_write_time(path, error);
  if (error) return {};
  const auto system_time = std::chrono::time_point_cast<
      std::chrono::system_clock::duration>(
      file_time - decltype(file_time)::clock::now() +
      std::chrono::system_clock::now());
  const auto time = std::chrono::system_clock::to_time_t(system_time);
#ifdef __3DS__
  // Missing archive timestamps in Azahar appear as the Unix epoch.
  if (time < 86400) return {};
#endif
  std::tm local{};
#if defined(_WIN32)
  if (localtime_s(&local, &time) != 0) return {};
#else
  if (localtime_r(&time, &local) == nullptr) return {};
#endif
  char formatted[32]{};
  return std::strftime(formatted, sizeof(formatted), "%Y-%m-%d %H:%M", &local)
             ? formatted
             : std::string{};
}

std::string directory_size_label(const std::filesystem::path& path) {
  std::error_code error;
  std::uintmax_t bytes{};
  for (std::filesystem::recursive_directory_iterator iterator(path, error), end;
       iterator != end && !error; iterator.increment(error)) {
    if (iterator->is_regular_file(error)) bytes += iterator->file_size(error);
  }
  if (error) return {};
  const auto kibibytes = std::max<std::uintmax_t>(1U, (bytes + 1023U) / 1024U);
  return std::to_string(kibibytes) + " KB";
}

} // namespace

struct Runtime::Implementation {
  struct GuestThread {
    int uid{};
    std::string name;
    std::uint32_t entry{};
    std::uint32_t priority{};
    std::uint32_t stack_address{};
    std::uint32_t stack_size{};
    std::uint32_t tls_address{};
    std::shared_ptr<psprecomp::State> state;
    std::thread host_thread;
    std::mutex sleep_mutex;
    std::condition_variable sleep_changed;
    std::uint32_t wakeup_count{};
    std::atomic<bool> finished{};
    std::int32_t result{};
  };

  struct Semaphore {
    std::mutex mutex;
    std::condition_variable changed;
    std::string name;
    int count{};
    int maximum{};
    std::uint64_t next_wait_ticket{};
    std::deque<std::uint64_t> waiting_tickets;
  };

  struct Mutex {
    std::mutex mutex;
    std::condition_variable changed;
    std::string name;
    int lock_count{};
    int owner_thread_id{-1};
  };

  struct EventFlag {
    std::mutex mutex;
    std::condition_variable changed;
    std::string name;
    std::uint32_t attributes{};
    std::uint32_t initial_bits{};
    std::uint32_t bits{};
    std::uint32_t waiting_threads{};
  };

  struct Mailbox {
    std::mutex mutex;
    std::condition_variable changed;
    std::string name;
    std::uint32_t attributes{};
    std::deque<mailbox_state::Message> messages;
    bool deleted{};
  };

  struct MemoryBlock {
    std::uint32_t address{};
    std::uint32_t size{};
  };

  struct FixedPool {
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<MemoryBlock> backing;
    std::vector<std::uint32_t> available;
  };

  struct VariablePool {
    std::mutex mutex;
    std::condition_variable changed;
    MemoryBlock backing;
    std::vector<MemoryBlock> available;
    std::unordered_map<std::uint32_t, std::uint32_t> allocated;
  };

  struct Directory {
    std::vector<io_state::DiscEntry> indexed;
    std::vector<std::filesystem::directory_entry> entries;
    std::size_t next{};
  };

  struct Callback {
    std::uint32_t entry{};
    std::uint32_t common_argument{};
  };

  struct GeCallback {
    std::uint32_t signal_entry{};
    std::uint32_t signal_argument{};
    std::uint32_t finish_entry{};
    std::uint32_t finish_argument{};
  };

  struct Alarm {
    std::mutex mutex;
    std::condition_variable changed;
    std::uint32_t handler{};
    std::uint32_t common{};
    std::uint32_t firings{};
    bool cancelled{};
    std::jthread host_thread;
  };

  struct SubInterrupt {
    std::mutex mutex;
    std::condition_variable changed;
    std::uint32_t interrupt_number{};
    std::uint32_t sub_interrupt_number{};
    std::uint32_t handler{};
    std::uint32_t argument{};
    std::uint32_t firings{};
    bool enabled{};
    bool cancelled{};
    std::jthread host_thread;
  };

  struct Module {
    std::filesystem::path path;
    bool started{};
  };

  std::uint8_t* memory{};
  std::size_t memory_size{};
  std::uint32_t memory_base{};
  std::vector<std::uint8_t> scratchpad;
  std::vector<std::uint8_t> video_memory;
  std::vector<std::uint8_t> volatile_memory;
  Configuration configuration;
  std::unordered_set<std::string> warned;
  std::unordered_map<int, int> files;
  std::unordered_map<int, io_state::FileView> file_views;
  std::unordered_set<int> sector_files;
  std::unordered_map<int, std::int64_t> async_results;
  std::unordered_map<int, Directory> directories;
  std::filesystem::path current_directory;
  io_state::DiscIndex disc_index;
  std::filesystem::path disc_image;
  std::unordered_map<std::string, std::uint32_t> disc_sectors;
  mutable std::mutex io_mutex;
  std::mutex objects_mutex;
  // Allegrex user threads share one CPU.  Generated guest code therefore
  // runs cooperatively under this lock and releases it only while an HLE call
  // blocks, matching PSP scheduling instead of racing guest memory on several
  // host cores.
  std::mutex guest_execution_mutex;
  std::condition_variable guest_execution_changed;
  std::uint64_t next_guest_ticket{};
  std::uint64_t serving_guest_ticket{};
  std::mutex exit_mutex;
  std::condition_variable exit_changed;
  std::unordered_map<int, std::shared_ptr<GuestThread>> threads;
  std::unordered_map<int, std::shared_ptr<Semaphore>> semaphores;
  std::unordered_map<int, std::shared_ptr<Mutex>> mutexes;
  std::unordered_map<int, std::shared_ptr<EventFlag>> event_flags;
  std::unordered_map<int, std::shared_ptr<Mailbox>> mailboxes;
  std::unordered_map<int, MemoryBlock> memory_blocks;
  std::unordered_map<int, std::shared_ptr<FixedPool>> fixed_pools;
  std::unordered_map<int, std::shared_ptr<VariablePool>> variable_pools;
  std::unordered_map<int, Callback> callbacks;
  std::unordered_map<int, GeCallback> ge_callbacks;
  std::unordered_map<int, std::shared_ptr<Alarm>> alarms;
  std::unordered_map<std::uint64_t, std::shared_ptr<SubInterrupt>>
      sub_interrupts;
  ge::Scheduler ge_scheduler;
  std::unordered_map<int, Module> modules;
  int next_file{3};
  int next_uid{0x100};
  std::uint32_t heap_cursor{};
  std::vector<MemoryBlock> free_heap_blocks;
  std::uint32_t stack_cursor{};
  std::atomic<bool> exit_requested{};
  bool verbose{};
  std::atomic<std::uint32_t> displayed_frames{};
  std::atomic<std::uint32_t> submitted_ge_lists{};
  std::uint64_t start_monotonic_microseconds{};
  std::uint64_t start_unix_seconds{};
  ge::State graphics;
#ifdef __3DS__
  ge::VertexProfile vertex_profile;
  bool use_pica_vertices{true};
#endif
  std::unique_ptr<ge::RenderBackend> ge_backend =
      std::make_unique<ge::HostRenderBackend>();
  std::atomic<std::uint32_t> savedata_status{};
  std::uint32_t savedata_parameters{};
  bool savedata_operation_complete{};
  std::uint64_t savedata_dialog_id{};
  bool savedata_dialog_presented{};
  std::string savedata_game;
  std::uint32_t savedata_mode{};
  std::vector<std::string> savedata_names;
  std::atomic<std::uint32_t> message_dialog_status{};
  std::uint32_t message_dialog_parameters{};
  std::uint64_t message_dialog_id{};
  std::atomic<std::uint32_t> osk_status{};
  std::uint32_t osk_parameters{};
  std::uint64_t osk_dialog_id{};
  std::atomic<std::uint32_t> active_utility{};
  std::uint64_t next_dialog_id{1U};

  int allocate_uid() { return next_uid++; }

  std::uint64_t elapsed_microseconds() const {
    return host::monotonic_microseconds() - start_monotonic_microseconds;
  }

  std::uint32_t allocate_heap(std::uint32_t size,
                              std::uint32_t alignment = 64) {
    for (std::size_t index = 0; index < free_heap_blocks.size(); ++index) {
      const auto block = free_heap_blocks[index];
      const auto address = align_up(block.address, alignment);
      if (address < block.address || address - block.address > block.size ||
          size > block.size - (address - block.address))
        continue;
      free_heap_blocks.erase(free_heap_blocks.begin() + index);
      if (address > block.address)
        free_heap_blocks.push_back({block.address, address - block.address});
      const auto end = address + size;
      const auto block_end = block.address + block.size;
      if (end < block_end)
        free_heap_blocks.push_back({end, block_end - end});
      return address;
    }
    const auto address = align_up(heap_cursor, alignment);
    if (size > stack_cursor || address > stack_cursor - size)
      return 0;
    heap_cursor = address + size;
    return memory_base + address;
  }

  void free_heap(std::uint32_t address, std::uint32_t size) {
    if (address == 0 || size == 0)
      return;
    free_heap_blocks.push_back({address, size});
    std::sort(free_heap_blocks.begin(), free_heap_blocks.end(),
              [](const MemoryBlock& left, const MemoryBlock& right) {
                return left.address < right.address;
              });
    for (std::size_t index = 1; index < free_heap_blocks.size();) {
      auto& previous = free_heap_blocks[index - 1U];
      const auto& current = free_heap_blocks[index];
      if (previous.address + previous.size == current.address) {
        previous.size += current.size;
        free_heap_blocks.erase(free_heap_blocks.begin() + index);
      } else {
        ++index;
      }
    }
  }

  std::uint32_t allocate_stack(std::uint32_t size) {
    size = align_up(size, 64);
    if (size > stack_cursor || stack_cursor - size < heap_cursor)
      return 0;
    stack_cursor -= size;
    return memory_base + stack_cursor;
  }

  std::filesystem::path resolve_path(std::string_view psp_path) const {
    std::string normalized(psp_path);
    std::replace(normalized.begin(), normalized.end(), '\\', '/');
    psp_path = normalized;
    const auto suffix = [](std::string_view value, std::string_view prefix) {
      value.remove_prefix(prefix.size());
      while (!value.empty() && value.front() == '/')
        value.remove_prefix(1);
      return value;
    };
    if (io_state::starts_with_case_insensitive(psp_path, "disc0:")) {
      return configuration.disc_root / suffix(psp_path, "disc0:");
    }
    if (io_state::starts_with_case_insensitive(psp_path, "umd0:")) {
      return configuration.disc_root / suffix(psp_path, "umd0:");
    }
    if (io_state::starts_with_case_insensitive(psp_path, "ms0:")) {
      return configuration.writable_root / suffix(psp_path, "ms0:");
    }
    if (!psp_path.empty() && psp_path.front() == '/')
      return configuration.disc_root / suffix(psp_path, "");
    std::filesystem::path current;
    {
      std::lock_guard lock(io_mutex);
      current = current_directory;
    }
    return (current.empty() ? configuration.disc_root
                            : current) /
           suffix(psp_path, "");
  }

  int descriptor(int psp_descriptor) const {
    if (psp_descriptor >= 0 && psp_descriptor <= 2)
      return psp_descriptor;
    std::lock_guard lock(io_mutex);
    const auto found = files.find(psp_descriptor);
    return found == files.end() ? -1 : found->second;
  }
};

using Implementation = Runtime::Implementation;

void request_guest_exit(Implementation& implementation) {
  implementation.exit_requested = true;
  implementation.exit_changed.notify_all();
  implementation.guest_execution_changed.notify_all();
  host::shutdown_audio();
  std::lock_guard lock(implementation.objects_mutex);
  for (const auto& [uid, semaphore] : implementation.semaphores) {
    static_cast<void>(uid);
    semaphore->changed.notify_all();
  }
  for (const auto& [uid, mutex] : implementation.mutexes) {
    static_cast<void>(uid);
    mutex->changed.notify_all();
  }
  for (const auto& [uid, event] : implementation.event_flags) {
    static_cast<void>(uid);
    event->changed.notify_all();
  }
  for (const auto& [uid, mailbox] : implementation.mailboxes) {
    static_cast<void>(uid);
    mailbox->changed.notify_all();
  }
  for (const auto& [uid, pool] : implementation.fixed_pools) {
    static_cast<void>(uid);
    pool->changed.notify_all();
  }
  for (const auto& [uid, pool] : implementation.variable_pools) {
    static_cast<void>(uid);
    pool->changed.notify_all();
  }
  for (const auto& [uid, thread] : implementation.threads) {
    static_cast<void>(uid);
    thread->sleep_changed.notify_all();
  }
  for (const auto& [uid, alarm] : implementation.alarms) {
    static_cast<void>(uid);
    alarm->changed.notify_all();
  }
  for (const auto& [key, interrupt] : implementation.sub_interrupts) {
    static_cast<void>(key);
    interrupt->changed.notify_all();
  }
}

bool acquire_guest_execution(Implementation& implementation) {
  std::unique_lock lock(implementation.guest_execution_mutex);
  const auto ticket = implementation.next_guest_ticket++;
  const auto ready = [&] {
    return ticket == implementation.serving_guest_ticket ||
           implementation.exit_requested.load(std::memory_order_relaxed);
  };
#ifdef __3DS__
  // The devkitARM condition-variable wait can leave a ticket waiter asleep
  // in Azahar after the previous PSP thread yields. Keep the ticket order and
  // give the 3DS scheduler a chance to run the thread holding the next ticket.
  while (!ready()) {
    lock.unlock();
    host::sleep_microseconds(100);
    lock.lock();
  }
#else
  implementation.guest_execution_changed.wait(lock, ready);
#endif
  if (implementation.exit_requested.load(std::memory_order_relaxed)) {
    guest_execution_locked = false;
    return false;
  }
  guest_execution_locked = true;
  return true;
}

void release_guest_execution(Implementation& implementation) {
  {
    std::lock_guard lock(implementation.guest_execution_mutex);
    guest_execution_locked = false;
    ++implementation.serving_guest_ticket;
  }
  implementation.guest_execution_changed.notify_all();
}

struct GuestExecutionLock {
  explicit GuestExecutionLock(Implementation& implementation)
      : implementation_(implementation), locked_(
            acquire_guest_execution(implementation_)) {}

  ~GuestExecutionLock() {
    if (locked_) release_guest_execution(implementation_);
  }

  [[nodiscard]] bool locked() const { return locked_; }

  GuestExecutionLock(const GuestExecutionLock&) = delete;
  GuestExecutionLock& operator=(const GuestExecutionLock&) = delete;

private:
  Implementation& implementation_;
  bool locked_{};
};

struct GuestExecutionPause {
  explicit GuestExecutionPause(Implementation& implementation)
      : implementation_(implementation), paused_(guest_execution_locked) {
    if (paused_) {
      release_guest_execution(implementation_);
    }
  }

  ~GuestExecutionPause() {
    if (paused_) static_cast<void>(acquire_guest_execution(implementation_));
  }

  GuestExecutionPause(const GuestExecutionPause&) = delete;
  GuestExecutionPause& operator=(const GuestExecutionPause&) = delete;

private:
  Implementation& implementation_;
  bool paused_{};
};

void execute_guest(Implementation& implementation, psprecomp::State& state) {
  for (;;) {
    {
      GuestExecutionLock execution_lock(implementation);
      if (!execution_lock.locked()) {
        state.stop_reason = psprecomp::StopReason::returned;
        return;
      }
      state.reservation = nullptr;
      implementation.configuration.guest_executor(state);
    }
    if (state.stop_reason != psprecomp::StopReason::step_limit)
      return;
    // Generated executors use a finite dispatch budget.  Releasing the guest
    // execution lock between slices gives a PSP thread made runnable by a
    // blocking HLE call a chance to resume instead of letting a guest-side
    // polling loop monopolize the emulated CPU.
    state.stop_reason = psprecomp::StopReason::running;
  }
}

void yield_guest(Implementation& implementation) {
  if (!guest_interrupts_enabled)
    return;
  GuestExecutionPause pause(implementation);
}

static void prepare_state_for_thread(Implementation& implementation,
                                    psprecomp::State& state) {
  state.scratchpad = implementation.scratchpad.data();
  state.scratchpad_size = implementation.scratchpad.size();
  state.video_memory = implementation.video_memory.data();
  state.video_memory_size = implementation.video_memory.size();
  state.volatile_memory = implementation.volatile_memory.data();
  state.volatile_memory_size = implementation.volatile_memory.size();
}

bool dispatch_guest_callback(Implementation& implementation,
                             psprecomp::State& state,
                             std::uint32_t entry,
                             std::uint32_t first_argument,
                             std::uint32_t second_argument,
                             std::uint32_t third_argument = 0U,
                             std::uint32_t* result = nullptr,
                             std::optional<std::uint32_t> gp_override =
                                 std::nullopt) {
  if (entry == 0U || !implementation.configuration.guest_executor)
    return false;
  constexpr std::uint32_t callback_stack_size = 0x4000U;
  std::uint32_t stack{};
  {
    std::lock_guard lock(implementation.objects_mutex);
    stack = implementation.allocate_heap(callback_stack_size);
  }
  if (stack == 0U)
    return false;
  state.reservation = nullptr;
  auto callback_state = state;
  callback_state.pc = entry;
  const auto guest_gp = gp_override.value_or(callback_state.gpr[28]);
  std::fill_n(callback_state.gpr, 32U, 0U);
  callback_state.gpr[4] = first_argument;
  callback_state.gpr[5] = second_argument;
  callback_state.gpr[6] = third_argument;
  callback_state.gpr[28] = guest_gp;
  callback_state.gpr[29] = stack + callback_stack_size - 64U;
  callback_state.gpr[31] = return_address;
  callback_state.branch_pending = false;
  callback_state.stop_reason = psprecomp::StopReason::running;
  callback_state.fault_address = 0U;
  callback_state.fault_instruction = 0U;
  callback_state.fault_pc = 0U;
  do {
    callback_state.reservation = nullptr;
    implementation.configuration.guest_executor(callback_state);
    if (callback_state.stop_reason == psprecomp::StopReason::step_limit) {
      callback_state.stop_reason = psprecomp::StopReason::running;
      yield_guest(implementation);
    }
  } while (callback_state.stop_reason == psprecomp::StopReason::running &&
           !implementation.exit_requested.load(std::memory_order_relaxed));
  if (result != nullptr) *result = callback_state.gpr[2];
  {
    std::lock_guard lock(implementation.objects_mutex);
    implementation.free_heap(stack, callback_stack_size);
  }
  if (implementation.verbose &&
      callback_state.stop_reason != psprecomp::StopReason::returned) {
    std::fprintf(stderr,
                 "[psprism:callback] stop entry=%08x reason=%u pc=%08x "
                 "fault=%08x\n",
                 entry, static_cast<unsigned>(callback_state.stop_reason),
                 callback_state.pc, callback_state.fault_address);
  }
  return callback_state.stop_reason == psprecomp::StopReason::returned;
}

bool dispatch_notify_callback(Implementation& implementation,
                             psprecomp::State& state, int uid,
                             std::uint32_t argument) {
  Implementation::Callback callback;
  {
    std::lock_guard lock(implementation.objects_mutex);
    const auto found = implementation.callbacks.find(uid);
    if (found == implementation.callbacks.end() ||
        !implementation.configuration.guest_executor)
      return false;
    callback = found->second;
  }
  return dispatch_guest_callback(implementation, state, callback.entry,
                                 static_cast<std::uint32_t>(uid), argument,
                                 callback.common_argument);
}

namespace {

#include "stubs/dispatch_includes.inc"
} // namespace

namespace pspsdk {

constexpr bool is_non_yielding_stub(std::string_view name) {
  constexpr std::string_view non_yielding[] = {
    "sceKernelGetSystemTimeLow",
    "sceKernelGetSystemTimeWide",
    "sceKernelGetSystemTime",
    "sceKernelLibcClock",
    "sceKernelLibcTime",
    "sceKernelLibcGettimeofday",
    "sceKernelSysClock2USec",
    "sceKernelSysClock2USecWide",
    "sceKernelUSec2SysClock",
    "sceKernelUSec2SysClockWide",
    "sceKernelGetThreadId",
    "sceKernelGetThreadCurrentPriority",
    "sceKernelReferThreadStatus",
    "sceKernelReferThreadRunStatus",
    "sceKernelReferThreadProfiler",
    "sceKernelReferGlobalProfiler",
    "sceKernelReferSystemStatus",
    "sceKernelGetGPI",
    "sceKernelSetGPO",
    "sceKernelGetModuleId",
    "sceKernelGetModuleIdByAddress",
    "sceKernelGetBlockHeadAddr",
    "sceKernelMaxFreeMemSize",
    "sceKernelTotalFreeMemSize",
    "sceKernelSetCompiledSdkVersion",
    "sceKernelSetCompiledSdkVersion370",
    "sceKernelSetCompiledSdkVersion500_505",
    "sceKernelSetCompiledSdkVersion603_605",
    "sceKernelSetCompilerVersion",
    "sceKernelCpuSuspendIntr",
    "sceKernelCpuResumeIntr",
    "sceKernelCpuResumeIntrWithSync",
    "sceKernelIsCpuIntrEnable",
    "sceKernelIsCpuIntrSuspended",
    "scePowerGetCpuClockFrequencyInt",
    "scePowerGetCpuClockFrequency",
    "scePowerGetBusClockFrequencyInt",
    "scePowerGetBusClockFrequency",
    "scePowerGetPllClockFrequencyFloat",
    "scePowerGetBatteryChargePercent",
    "scePowerGetBatteryLifePercent",
    "scePowerGetBatteryLifeTime",
    "scePowerIsBatteryCharging",
    "scePowerSetCpuClockFrequency",
    "scePowerSetBusClockFrequency",
    "scePowerTick",
    "sceKernelPowerTick",
    "sceKernelPowerLock",
    "sceKernelPowerUnlock",
    "sceDisplayGetVcount",
    "sceDisplayGetFramePerSec",
    "sceDisplayGetFrameBuf",
    "sceDisplayGetCurrentHcount",
    "sceDisplayIsVblank",
    "sceDisplaySetMode",
    "sceDisplaySetHoldMode",
    "sceKernelMemcpy",
    "sceKernelMemset",
    "sceDmacMemcpy",
    "sceDmacTryMemcpy",
    "sceKernelTryAllocateVpl",
    "sceKernelTryAllocateFpl",
    "sceKernelDcacheWritebackAll",
    "sceKernelDcacheWritebackInvalidateAll",
    "sceKernelDcacheWritebackRange",
    "sceKernelDcacheWritebackInvalidateRange",
    "sceKernelPollEventFlag",
    "sceKernelPollSema",
    "sceKernelPollMbx",
    "sceKernelReferEventFlagStatus",
    "sceKernelClearEventFlag",
    "sceGeEdramGetAddr",
    "sceGeEdramGetSize",
    "sceGeEdramSetAddrTranslation",
    "sceGeGetCmd",
    "sceGeSaveContext",
    "sceGeRestoreContext",
    "sceUtilityGetSystemParamInt",
    "sceUtilityGetSystemParamString",
    "sceUtilitySetSystemParamInt",
    "sceImposeGetLanguageMode",
    "sceImposeSetLanguageMode",
    "sceKernelPrintf",
    "sceKernelStdout",
    "sceKernelStderr",
    "sceKernelStdin",
    "sceCtrlPeekBufferPositive",
    "sceCtrlSetSamplingMode",
    "sceCtrlSetSamplingCycle",
    "sceCtrlSetIdleCancelThreshold",
    "sceUmdCheckMedium",
    "sceUmdGetDriveStat",
    "sceUmdGetErrorStat",
    "sceRtcGetCurrentTick",
    "sceRtcGetTickResolution",
    "sceRtcSetTick",
    "sceRtcGetTick",
    "sceRtcGetCurrentClock",
    "sceRtcGetCurrentClockLocalTime",
    "sceRtcGetTime_t",
    "sceRtcCompareTick",
    "sceRtcGetAccumulativeTime",
    "sceWlanGetEtherAddr",
    "sceWlanGetSwitchState",
    "sceNetGetLocalEtherAddr",
    "sceNetEtherNtostr",
    "sceNetEtherStrton",
    "sceNetInetGetErrno",
    "sceAtracGetBitrate",
    "sceAtracGetChannel",
    "sceAtracGetMaxSample",
    "sceAtracGetNextSample",
    "sceAtracGetRemainFrame",
    "sceAtracGetSoundSample",
    "sceAtracGetStreamDataInfo",
    "sceAtracGetSecondBufferInfo",
    "sceAtracGetBufferInfoForResetting",
    "sceAtracGetLoopStatus",
    "sceAtracGetInternalErrorInfo",
    "sceAtracGetAtracID",
    "sceAudioGetChannelRestLength",
    "sceAudioOutput2GetRestSample",
    "sceAudioOutput2ChangeLength",
    "__sceSasGetOutputmode",
    "__sceSasGetEndFlag",
    "__sceSasGetEnvelopeHeight",
    "__sceSasGetAllEnvelopeHeights",
    "__sceSasGetGrain",
    "__sceSasGetPauseFlag",
    "__sceSasSetADSR",
    "__sceSasSetADSRmode",
    "__sceSasSetGrain",
    "__sceSasSetKeyOff",
    "__sceSasSetKeyOn",
    "__sceSasSetNoise",
    "__sceSasSetOutputmode",
    "__sceSasSetPause",
    "__sceSasSetPitch",
    "__sceSasSetSL",
    "__sceSasSetSimpleADSR",
    "__sceSasSetVoice",
    "__sceSasSetVoicePCM",
    "__sceSasSetVolume",
    "__sceSasRevEVOL",
    "__sceSasRevParam",
    "__sceSasRevType",
    "__sceSasRevVON",
  };
  for (const auto& item : non_yielding) {
    if (name == item) {
      return true;
    }
  }
  return false;
}

#ifdef __3DS__
#define TRACE_GUEST_IMPORT(name) ScopedImportProbe probe(#name, state)
#else
#define TRACE_GUEST_IMPORT(name) static_cast<void>(0)
#endif
#define PSPSDK_STUB(name)                                                  \
  void name(psprecomp::State& state) {                                     \
    auto& implementation = Runtime::instance().implementation();           \
    TRACE_GUEST_IMPORT(name);                                              \
    ::refract::name(implementation, state);                                \
    if (implementation.exit_requested) {                                   \
      state.stop_reason = psprecomp::StopReason::returned;                  \
    } else if constexpr (!is_non_yielding_stub(#name)) {                   \
      yield_guest(implementation);                                         \
    }                                                                      \
  }
#include <refract/psp_sdk_stubs.inc>
#undef PSPSDK_STUB
#undef TRACE_GUEST_IMPORT
} // namespace pspsdk


Runtime& Runtime::instance() {
  static Runtime runtime;
  return runtime;
}

Runtime::Runtime() : implementation_(new Implementation) {}

Runtime::~Runtime() {
  wait_for_guest_threads();
  {
    std::lock_guard lock(implementation_->io_mutex);
    for (const auto& [psp_descriptor, host_descriptor] : implementation_->files) {
      static_cast<void>(psp_descriptor);
      host_file::close(host_descriptor);
    }
  }
  delete implementation_;
}

void Runtime::set_verbose(bool enabled) {
  implementation_->verbose = enabled;
  host::set_verbose_logging(enabled);
}

void Runtime::configure(std::uint8_t* memory, std::size_t size,
                        std::uint32_t base, Configuration configuration) {
  implementation_->memory = memory;
  implementation_->memory_size = size;
  implementation_->memory_base = base;
  implementation_->scratchpad.assign(16U * 1024U, 0);
  implementation_->video_memory.assign(2U * 1024U * 1024U, 0);
  implementation_->volatile_memory.assign(4U * 1024U * 1024U, 0);
  {
    std::lock_guard graphics_lock(implementation_->graphics.mutex);
    implementation_->graphics.reset();
    implementation_->ge_scheduler.reset();
  }
  implementation_->start_monotonic_microseconds =
      host::monotonic_microseconds();
  implementation_->start_unix_seconds = host::unix_seconds();
  implementation_->heap_cursor =
      align_up(static_cast<std::uint32_t>(configuration.image_size), 64U);
  implementation_->stack_cursor =
      size > initial_thread_stack_size
          ? static_cast<std::uint32_t>(size - initial_thread_stack_size)
          : static_cast<std::uint32_t>(size);
  constexpr std::uint32_t user_memory_start = 0x08800000U;
  const auto image_start = base + configuration.image_start;
  if (base <= user_memory_start && image_start > user_memory_start &&
      image_start <= base + size) {
    implementation_->free_heap_blocks.push_back(
        {user_memory_start, image_start - user_memory_start});
  }
  if (configuration.disc_root.empty()) {
    if (const auto* value = std::getenv("REFRACT_DISC_ROOT")) {
      configuration.disc_root = value;
    } else {
      configuration.disc_root = std::filesystem::current_path() / "disc";
    }
  }
  if (configuration.writable_root.empty()) {
    if (const auto* value = std::getenv("REFRACT_WRITABLE_ROOT")) {
      configuration.writable_root = value;
    } else {
      configuration.writable_root =
          std::filesystem::current_path() / ".refract" / "ms0";
    }
  }
#ifdef __3DS__
  const auto game_dir = configuration.disc_root.parent_path();
  host::n3ds::set_azahar_hle_audio(
      std::filesystem::is_regular_file(game_dir / "azahar-hle-audio"));
  host::n3ds::frame_profile.enabled =
      std::filesystem::is_regular_file(game_dir / "profile-frames");
  if (std::filesystem::is_regular_file(game_dir / "profile-ge"))
    ge::probe::start(game_dir);
  implementation_->use_pica_vertices =
      !std::filesystem::is_regular_file(game_dir / "cpu-vertices");
  trace_guest_imports =
      std::filesystem::is_regular_file(game_dir / "trace-imports");
  if (std::filesystem::is_regular_file(game_dir / "profile-vertices"))
    implementation_->vertex_profile.start();
#endif
  std::filesystem::create_directories(configuration.writable_root);
  implementation_->configuration = std::move(configuration);
  implementation_->current_directory = implementation_->configuration.disc_root;
  if (const auto* value = std::getenv("REFRACT_DISC_IMAGE")) {
    implementation_->disc_image = value;
  } else {
    implementation_->disc_image =
        implementation_->configuration.disc_root.parent_path() / "original" /
        "disc.iso";
  }
  {
    implementation_->disc_index.load(implementation_->configuration.disc_root,
        implementation_->disc_image.parent_path() / "disc-index.tsv");
    std::ifstream sectors(implementation_->disc_image.parent_path() /
                          "disc-sectors.tsv");
    std::string line;
    while (std::getline(sectors, line)) {
      const auto separator = line.find('\t');
      if (separator == std::string::npos)
        continue;
      try {
        implementation_->disc_sectors.emplace(
            line.substr(separator + 1U),
            static_cast<std::uint32_t>(std::stoul(line.substr(0, separator))));
      } catch (const std::exception&) {
      }
    }
  }
  host::initialize_frontend();
#ifdef __3DS__
  // Use the same disc index as guest I/O. No extracted game art needs to
  // be bundled with the executable, and ELF-only builds can omit the ISO.
  const auto artwork = [&](const char* name) -> std::vector<std::uint8_t> {
    constexpr std::size_t limit = 1U << 20;
    const auto path = implementation_->configuration.disc_root / "PSP_GAME" / name;
    const auto* entry = implementation_->disc_index.find(path);
    if (!entry) return read_binary_file(path, limit);
    if (entry->directory || !entry->view.size || entry->view.size > limit)
      return {};
    std::ifstream input(implementation_->disc_image, std::ios::binary);
    input.seekg(static_cast<std::streamoff>(entry->view.base));
    std::vector<std::uint8_t> bytes(entry->view.size);
    if (!input.read(reinterpret_cast<char*>(bytes.data()), bytes.size()))
      return {};
    return bytes;
  };
  host::n3ds::show_backdrop(artwork("PIC1.PNG"), artwork("ICON0.PNG"));
#endif
  if (implementation_->verbose) {
    const auto disc = implementation_->configuration.disc_root.string();
    const auto writable =
        implementation_->configuration.writable_root.string();
    std::fprintf(stderr, "[psprism:host] disc=%s writable=%s\n",
                 disc.c_str(), writable.c_str());
  }
}

void Runtime::log(const char* format, std::uint32_t first,
                  std::uint32_t second) {
  if (implementation_->verbose)
    std::fprintf(stderr, format, first, second);
}

void Runtime::prepare_state(psprecomp::State& state) {
  state.scratchpad = implementation_->scratchpad.data();
  state.scratchpad_size = implementation_->scratchpad.size();
  state.video_memory = implementation_->video_memory.data();
  state.video_memory_size = implementation_->video_memory.size();
  state.volatile_memory = implementation_->volatile_memory.data();
  state.volatile_memory_size = implementation_->volatile_memory.size();
}

void Runtime::execute_guest(psprecomp::State& state) {
  ::refract::execute_guest(*implementation_, state);
}

void Runtime::run_host_loop() {
  host::run_event_loop();
  request_guest_exit(*implementation_);
  wait_for_guest_threads();
}

void Runtime::wait_for_guest_threads() {
  for (;;) {
    std::vector<std::shared_ptr<Implementation::GuestThread>> pending;
    {
      std::lock_guard lock(implementation_->objects_mutex);
      for (const auto& [uid, thread] : implementation_->threads) {
        static_cast<void>(uid);
        if (thread->host_thread.joinable())
          pending.push_back(thread);
      }
    }
    if (pending.empty())
      return;
    for (const auto& thread : pending) {
      if (thread->uid != current_thread_id && thread->host_thread.joinable())
        thread->host_thread.join();
    }
  }
}

Runtime::Implementation& Runtime::implementation() {
  return *implementation_;
}

void Runtime::warn_unimplemented(psprecomp::State& state,
                                std::string_view name) {
  state.gpr[2] = unimplemented;
  if (implementation_->verbose && implementation_->warned.emplace(name).second) {
    std::fprintf(stderr, "[psprism:host] unimplemented: %.*s\n",
                 static_cast<int>(name.size()), name.data());
  }
}

#ifdef __3DS__
namespace host::n3ds {
void report_guest_imports() {
  if (!trace_guest_imports)
    return;
  static auto last = svcGetSystemTick();
  const auto now = svcGetSystemTick();
  if (now - last < 5ULL * SYSCLOCK_ARM11)
    return;
  last = now;
  auto& implementation = Runtime::instance().implementation();
  std::fprintf(stderr, "[psprism:import-probe] frame=%lu lists=%lu",
               static_cast<unsigned long>(implementation.displayed_frames.load()),
               static_cast<unsigned long>(implementation.submitted_ge_lists.load()));
  for (const auto& probe : import_probes)
    if (const auto* name = probe.name.load(std::memory_order_relaxed))
      std::fprintf(stderr, " %d:%s:%s:%08lx:%08lx:%08lx",
                   probe.uid.load(), probe.in_import.load() ? "in" : "after",
                   name, static_cast<unsigned long>(probe.pc.load()),
                   static_cast<unsigned long>(probe.ra.load()),
                   static_cast<unsigned long>(probe.arg.load()));
  std::unique_lock objects(implementation.objects_mutex, std::try_to_lock);
  if (objects.owns_lock())
    for (const auto& [uid, sem] : implementation.semaphores) {
      std::unique_lock lock(sem->mutex, std::try_to_lock);
      if (lock.owns_lock() && !sem->waiting_tickets.empty())
        std::fprintf(stderr, " sem=%d(count=%d,waiting=%u)", uid, sem->count,
                     static_cast<unsigned>(sem->waiting_tickets.size()));
    }
  std::fputc('\n', stderr);
}
} // namespace host::n3ds
#endif

} // namespace refract
