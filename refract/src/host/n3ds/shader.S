.section .rodata
.balign 4
.global psprism_3ds_shader
psprism_3ds_shader:
.incbin PSPRISM_SHADER
.Lend:
.balign 4
.global psprism_3ds_shader_size
psprism_3ds_shader_size:
.word .Lend - psprism_3ds_shader
