  ' Flag polling test: how many frame flags does the Z80 see in 131072 reads (116 frames)? The count goes to $DF02
  MODE 0
  PRINT AT 33,"STATUS POLLING TEST"
  WAIT
  ASM di
  ASM in a,($bf)
  ASM ld a,1
  ASM ld ($DF01),a
  ASM ld hl,0
  ASM ld c,2
  ASM vp0: ld de,0
  ASM vp1: in a,($bf)
  ASM rla
  ASM jr nc,vp2
  ASM inc hl
  ASM vp2: dec de
  ASM ld a,d
  ASM or e
  ASM jr nz,vp1
  ASM dec c
  ASM jr nz,vp0
  ASM ld ($DF02),hl
  ASM ld a,2
  ASM ld ($DF01),a
  ASM vp3: jr vp3
