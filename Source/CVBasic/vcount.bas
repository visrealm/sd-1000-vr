  ' SC-3000 V counter test. Results at $D000 (raw reads), $E000 (pairs: $7E, PICO9918 line), $DF00 (summary)
  CONST PAIRS = 2048
  MODE 0
  CLS
  PRINT AT 33,"SMS V COUNTER ON AN SC-3000"
  PRINT AT 97,"PORT $7E NOW:"
  PRINT AT 161,"LINES COMPARED:"
  PRINT AT 193,"SAME:"
  PRINT AT 225,"ONE OUT:"
  PRINT AT 257,"WORSE:"
  PRINT AT 321,"ROUNDS:"
  #rounds = 0
  VDP(57) = $1C
  VDP(57) = $1C
again:
  FOR f = 0 TO 30
    WAIT
    v = INP($7E)
    PRINT AT 112,<3>v
  NEXT f
  ASM di
  ASM ld hl,$D000
  ASM ld b,0
  ASM vt1: in a,($7e)
  ASM ld (hl),a
  ASM inc hl
  ASM djnz vt1
  ASM vt2: in a,($7f)
  ASM ld (hl),a
  ASM inc hl
  ASM djnz vt2
  ASM ld a,3
  ASM out ($bf),a
  ASM ld a,$8f
  ASM out ($bf),a
  ASM ld hl,$E000
  ASM ld bc,2048
  ASM vt3: in a,($7e)
  ASM ld (hl),a
  ASM inc hl
  ASM in a,($81)
  ASM ld (hl),a
  ASM inc hl
  ASM dec bc
  ASM ld a,b
  ASM or c
  ASM jr nz,vt3
  ASM xor a
  ASM out ($bf),a
  ASM ld a,$8f
  ASM out ($bf),a
  ASM in a,($bf)
  ASM ei
  #n = 0
  #same = 0
  #one = 0
  #a = $E000
  FOR #i = 1 TO PAIRS
    v = PEEK(#a)
    l = PEEK(#a + 1)
    IF l < 216 THEN
      #n = #n + 1
      d = v - l
      IF d = 0 THEN #same = #same + 1
      IF d = 1 THEN #one = #one + 1
      IF d = 255 THEN #one = #one + 1
    END IF
    #a = #a + 2
  NEXT #i
  PRINT AT 177,<5>#n
  PRINT AT 209,<5>#same
  PRINT AT 241,<5>#one
  #w = #n - #same - #one
  PRINT AT 273,<5>#w
  #rounds = #rounds + 1
  PRINT AT 337,<5>#rounds
  POKE $DF00, #rounds
  GOTO again
