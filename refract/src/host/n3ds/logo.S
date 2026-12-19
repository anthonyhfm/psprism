.section .rodata
.balign 4
.global psprism_3ds_logo
psprism_3ds_logo:
.incbin "data/psprism_logo.png"
.Llogo_end:
.balign 4
.global psprism_3ds_logo_size
psprism_3ds_logo_size:
.word .Llogo_end - psprism_3ds_logo
