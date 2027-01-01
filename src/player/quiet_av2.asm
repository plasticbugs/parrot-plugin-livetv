;=========================================================================
; Movies 1.1.3's quiet player for AV2 movies (megademo3.asm's stream, as
; the movie converter makes it). The cart serves this in place of the
; file's own kernel when that is the converter's AV2 kernel, byte for byte
; (cvplay.c, quiet_install), and lays each 16K bank of the stream out again
; as it loads it (qconv.h). Every read the console makes stays in /8000:
;
;   $8000-$8FBE  this kernel                 (the cart: A12 low)
;   $8FBF        $00: L of the window's start
;   $8FC0-$8FFF  selects, n = A0-A5, every byte $90 (sub b)
;   $9000-$9FFF  the stream window, 4K       (the cart: A12 high)
;
; so the console's select lines no longer switch between /8000 and /C000
; on every read, as megademo3.asm's do (its stream is at $C000-$FFBF): the
; noise the quiet frame plugins got rid of.
;
; A bank is 4 windows. The window step is "ld hl,(WSTEP)": it reads $8FBF
; (L = $00) and $8FC0 (H = $90), which is the select n = 0: the cart moves to
; the next window inside the instruction, and the stream goes on at $9000.
; The packet where a window ends is a W packet: its bytes up to the step
; are at the end of the old window, the rest at $9000 of the new.
; Each select is followed by "sub b" ($90), the byte at every select
; address: an opcode fetched while the cart is still busy with the select
; gets $90, which is that opcode anyway (Movies 1.1.2's lesson).
;
;   select   n                     the cart
;   $8FC0    0                     the next window of this bank
;   $8FC1    1                     bank 0 (restart; LOOP)
;   $8FE0+c  32 + c (c 0..29)      the next bank; c is the report (controls)
;
; Timing is megademo3.asm's, actual T (T-states plus the console's wait on
; each opcode fetch; test/qcheck.py checks it on z80t against megademo3):
; every PSG write at the same actual T (sample A at 0, B at 219, 438 a
; packet: 614 on the console with the PSG's READY), the VRAM writes >= 28
; actual T apart, and from power-on to the first select the same T too, so
; the sound is megademo3's to the T. What pays for the window steps:
;   - the dispatch is a table: the cart writes each packet's opcode as its
;     handler's address in PAGE, and "ld e,(hl) / inc hl / ex de,hl /
;     jp (hl)" and the handler's "ex de,hl" bring ADDR to 84 T (85 in
;     megademo3), the others to 95 (IDLE 101, CONT 117, BANK 133);
;   - each handler ends with its own copy of the period (sample A and the
;     dispatch): no "jp period", 11 T more in each packet.
;
; The controls are ctl_av2.asm's: CONT and IDLE look at the joystick, BANK
; at the keypad and reports in its select (n = 32 + code, the same codes:
; bankmap.h's bm_select_ctl, controls.h). The joystick as last seen is IXl,
; the presses since the last bank IXh (DE is the dispatch's). (Neither is
; set at the start, to keep megademo3's T: the first report is the cart's
; to ignore, as controls.h does.) The cart's exit (the menu combo, a pad's
; B) makes bank_exit's "jp z,leave" a jp.
;
; A misread opcode. PAGE's bytes that are no handler's are $FF, RST 38,
; which the BIOS sends to $801E: rst38, BANK's path. The stream goes on at
; the next bank (Movies 1.0.8's rule), and BANK sets up everything a packet
; relies on (HL, C, D). The cart fills a window's unused bytes with $FF too.
; Only ADDR's and ADDR-W's first bytes are code in PAGE (their timing has
; no room for a jump); every other entry is a "jp" to code whose low
; address byte is an ALU opcode, and whose first instruction is the
; "ex de,hl": landing on a jp's address bytes runs them as ALU opcodes and
; then the next entry's jp. Landing inside ADDR's or ADDR-W's bytes skips
; their "ex de,hl", so their tails set D to PAGE's: the next dispatch stays
; in PAGE whatever HL held. test/qcheck.py lands on all 256 with made-up
; streams: no path leaves the kernel, every one gets back to BANK.
;
;   assemble: sjasmplus --sym=quiet_av2.sym quiet_av2.asm -> quiet_av2.bin
;   (qgen.py: its report tables, the handlers' opcodes -> a header)
;=========================================================================
                DEVICE  NOSLOT64K

PSG             EQU     0xFF
VDP_DATA        EQU     0xBE
VDP_CTRL        EQU     0xBF
STACK_TOP       EQU     0x7400
JOY_MODE        EQU     0xC0            ; out: the controllers read the joystick
KEY_MODE        EQU     0x80            ; out: ...the keypad
CTRL1           EQU     0xFC
WINDOW          EQU     0x9000
SEL             EQU     0x8FC0          ; the selects, $8FC0 + n
SEL_RESTART     EQU     SEL + 1         ; n = 1: bank 0
WSTEP           EQU     SEL - 1         ; ld hl,(WSTEP): $00 from $8FBF, $90 from $8FC0 (n = 0)
PAGE            EQU     0x8100          ; the handlers' entries: a packet's opcode is the low byte
T2              EQU     0x8D00          ; keypad -> 5 for *, + 10 for right fire (qgen.py)
T13             EQU     0x8E00          ; (presses & 15) | (joystick & $40) -> $E0 + direction + 10 for left fire

; code a stub jumps to: at a low address byte of $80-$BF (an ALU opcode)
                MACRO   TARGET
                IF      ($ & 0xFF) < 0x80
                DS      0x80 - ($ & 0xFF), 0xFF
                ELSEIF  ($ & 0xFF) > 0xBF
                DS      0x180 - ($ & 0xFF), 0xFF
                ENDIF
                ENDM

                ORG     0x8000
                DB      0x55,0xAA               ; skip the BIOS title screen
                DW      0,0,0,0
                DW      start
                DUP     6                       ; RST 8..30
                ret
                nop
                nop
                EDUP
                jp      rst38                   ; RST 38 ($801E): a $FF opcode
                retn                            ; NMI (never: the VDP's interrupt is off)
                nop
                DB      "MEGA AV2/QUIET/2026",0

start:          di
                ld      sp,STACK_TOP
                xor     a
                ld      i,a                     ; (refresh at $00xx: never the cart)
                im      1
                call    vdp_init
                call    psg_init
                out     (JOY_MODE),a
                ld      d,PAGE >> 8             ; (megademo3: xor a / ld (ARMED),a, 19 T)
                jp      restart
restart:        ld      a,(SEL_RESTART)         ; READ: bank 0
                sub     b                       ; (the select's byte: on time or late)
                inc     hl                      ; (megademo3: xor a / ld (BANKVAR),a, 19 T)
                inc     hl
                ld      hl,WINDOW
                ld      c,PSG                   ; every packet path leaves C = PSG, D = PAGE >> 8
period:         outi                            ; sample A: ch2             0
                outi                            ; ch1
                outi                            ; ch0
                ld      e,(hl)                  ; the opcode: its handler's low address
                inc     hl
                ex      de,hl
                jp      (hl)                    ; 79

; each handler's end: the next packet's sample A at 438, and its dispatch
                MACRO   NEXT
                outi
                outi
                outi
                ld      e,(hl)
                inc     hl
                ex      de,hl
                jp      (hl)
                ENDM

; the RST 38 of a misread opcode (or a $FF fetched anywhere): BANK's path
rst38:          pop     af                      ; (its return address)
                ex      de,hl                   ; (from PAGE: HL the stream again)
                ld      c,PSG
                ld      d,PAGE >> 8
                jp      bank

;-------------------------------------------------------------------------
; PAGE: $FF (RST 38) but for the entries
                BLOCK   PAGE - $, 0x00
                BLOCK   0x87, 0xFF
; ADDR  A 0 lo hi|$40 d0 d1 d2 B d3 d4 d5 d6 d7
h_addr:         ex      de,hl                   ; 79
                ld      c,VDP_CTRL              ; 84
                outi                            ; address low               92
                outi                            ; address high, $40         110
                ld      c,VDP_DATA              ; 128
                outi                            ; d0                        136
                jp      addr_1                  ; 154 (a VRAM write's spacer, 11)
; The rest are jumps, each with an RST 38 after it: a misread opcode that
; lands in a jump's address runs its two bytes (ALU ops: TARGET keeps the
; low byte $80-$BF, and the high byte is $82-$88) and then RST 38, BANK,
; never the next jump (a window step, or LOOP's restart).
                DB      0xFF
; CONT  A 2 d0 d1 d2 B d3..d7; CONT-W0: the step first; CONT-W4: between d4 and d5
h_cont:         jp      cont                    ; 79
                DB      0xFF
h_contw0:       jp      contw0
                DB      0xFF
h_contw4:       jp      contw4
                DB      0xFF
; IDLE  A 1 B; IDLE-W: the step before B
h_idle:         jp      idle
                DB      0xFF
h_idlew:        jp      idlew
                DB      0xFF
; BANK  A 3 B
h_bank:         jp      bank
                DB      0xFF
; LOOP  A 4: bank 0 (the only path with no timing to keep)
h_loop:         jp      loop
                BLOCK   PAGE + 0xE7 - $, 0xFF
; ADDR-W  ADDR with the window step between d3 and d4 (E: $E7, a PSG port)
h_addrw:        ex      de,hl
                ld      c,VDP_CTRL
                outi
                outi
                ld      c,VDP_DATA
                outi                            ; d0
                jp      addrw_1
                BLOCK   PAGE + 0x100 - $, 0xFF

;-------------------------------------------------------------------------
                TARGET
addr_1:         outi                            ; d1                        165
                nop
                nop
                outi                            ; d2                        193
                ld      c,PSG                   ; 211
                outi                            ; sample B                  219
                outi
                outi
                ld      c,VDP_DATA              ; 273
                outi                            ; d3                        281
                nop
                nop
                outi                            ; d4                        309
                nop
                nop
                outi                            ; d5                        337
                nop
                nop
                outi                            ; d6                        365
                nop
                nop
                outi                            ; d7                        393
                ld      c,PSG                   ; 411
                ld      d,PAGE >> 8             ; 419 (in case h_addr's ex de,hl was skipped)
                jp      addr_2                  ; 427
addr_2:         NEXT                            ; 438

                TARGET
addrw_1:        outi                            ; d1                        165
                nop
                nop
                outi                            ; d2                        193
                ld      c,PSG                   ; 211
                outi                            ; sample B                  219
                outi
                outi
                ld      c,VDP_DATA              ; 273
                outi                            ; d3                        281
                ld      hl,(WSTEP)              ; THE WINDOW STEP           299
                sub     b                       ; 316
                outi                            ; d4, from $9000            321
                inc     iy                      ; 339
                outi                            ; d5                        351
                nop
                nop
                outi                            ; d6                        379
                nop
                nop
                outi                            ; d7                        407
                ld      c,e                     ; 425: $E7, the PSG
                ld      d,PAGE >> 8             ; 430 (in case h_addrw's ex de,hl was skipped)
                NEXT                            ; 438

                TARGET
cont:           ex      de,hl                   ; 90
                in      a,(CTRL1)               ; 95: the joystick now
                ld      e,a                     ; 107
                cpl                             ; 112
                inc     iy                      ; 117
                ld      c,VDP_DATA              ; 129
                outi                            ; d0                        137
                and     ixl                     ; 155: down now, up before
                outi                            ; d1                        165
                or      ixh                     ; 183: and the presses so far
                outi                            ; d2                        193
                ld      c,PSG                   ; 211
                outi                            ; sample B                  219
                outi
                outi
                ld      c,VDP_DATA              ; 273
                outi                            ; d3                        281
                ld      ixh,a                   ; 299: the presses
                outi                            ; d4                        309
                ld      ixl,e                   ; 327: the joystick
                outi                            ; d5                        337
                nop
                nop
                outi                            ; d6                        365
                nop
                nop
                outi                            ; d7                        393
                ld      c,PSG                   ; 411
                ld      a,0                     ; 419
                jp      cont_2                  ; 427
cont_2:         NEXT                            ; 438

                TARGET
contw0:         ex      de,hl                   ; 90
                ld      hl,(WSTEP)              ; THE WINDOW STEP           95
                sub     b                       ; 112
                in      a,(CTRL1)               ; 117
                ld      c,VDP_DATA              ; 129
                outi                            ; d0, from $9000            137
                ld      e,a                     ; 155
                cpl                             ; 160
                outi                            ; d1                        165
                and     ixl                     ; 183
                outi                            ; d2                        193
                ld      c,PSG                   ; 211
                outi                            ; sample B                  219
                outi
                outi
                ld      c,VDP_DATA              ; 273
                outi                            ; d3                        281
                or      ixh                     ; 299
                outi                            ; d4                        309
                ld      ixh,a                   ; 327
                outi                            ; d5                        337
                ld      ixl,e                   ; 355
                outi                            ; d6                        365
                nop
                nop
                outi                            ; d7                        393
                ld      c,PSG                   ; 411
                ld      a,0                     ; 419
                jp      contw0_2                ; 427
contw0_2:       NEXT                            ; 438

                TARGET
contw4:         ex      de,hl                   ; 90
                in      a,(CTRL1)               ; 95
                ld      e,a                     ; 107
                cpl                             ; 112
                inc     iy                      ; 117
                ld      c,VDP_DATA              ; 129
                outi                            ; d0                        137
                and     ixl                     ; 155
                outi                            ; d1                        165
                or      ixh                     ; 183
                outi                            ; d2                        193
                ld      c,PSG                   ; 211
                outi                            ; sample B                  219
                outi
                outi
                ld      c,VDP_DATA              ; 273
                outi                            ; d3                        281
                ld      ixh,a                   ; 299 (before the step's sub b)
                outi                            ; d4                        309
                ld      hl,(WSTEP)              ; THE WINDOW STEP           327
                sub     b                       ; 344
                outi                            ; d5, from $9000            349
                ld      ixl,e                   ; 367
                outi                            ; d6                        377
                inc     iy                      ; 395
                outi                            ; d7                        407
                ld      c,PSG                   ; 425
                nop                             ; 433
                NEXT                            ; 438

; the joystick, in IDLE: IXh |= down now & up before, IXl = now (62 T)
                MACRO   JOYSTICK
                in      a,(CTRL1)
                ld      e,a
                cpl
                and     ixl
                or      ixh
                ld      ixh,a
                ld      ixl,e
                ENDM

                TARGET
idle:           ex      de,hl                   ; 90
                JOYSTICK                        ; 95
                ld      b,3                     ; 157
1:              djnz    1B                      ; 165: 14 + 14 + 9
                nop                             ; 202
                inc     iy                      ; 207
                outi                            ; sample B                  219
                outi
                outi
                ld      b,11                    ; 273
1:              djnz    1B                      ; 281: 10 * 14 + 9
                ld      a,0                     ; 430
                NEXT                            ; 438

                TARGET
idlew:          ex      de,hl                   ; 90
                ld      hl,(WSTEP)              ; THE WINDOW STEP           95
                sub     b                       ; 112
                JOYSTICK                        ; 117
                inc     iy                      ; 179
                inc     iy                      ; 191
                nop                             ; 203
                jp      idlew_1                 ; 208
idlew_1:        outi                            ; sample B, from $9000      219
                outi
                outi
                ld      b,11                    ; 273
1:              djnz    1B                      ; 281
                ld      a,0                     ; 430
                NEXT                            ; 438

                TARGET
loop:           ex      de,hl                   ; 95
                inc     hl                      ; megademo3's LOOP goes down its
                inc     hl                      ; dispatch to 133, then jp restart:
                inc     hl                      ; the next sample A at 196 T, so
                inc     hl                      ; 38 T more here (HL is set again)
                nop
                nop                             ; 133
                jp      restart                 ; 144, as megademo3's

; BANK: the keypad, the report in the select, the next bank. Also where a
; misread opcode goes (rst38): it sets up all a packet needs.
                TARGET
bank:           ex      de,hl                   ; 90
                in      a,(CTRL1)               ; 95: the joystick now
                ld      e,a                     ; 107
                cpl                             ; 112
                and     ixl                     ; 117
                or      ixh                     ; 127: the presses in this bank
                and     0x0F                    ; 137: (the directions)
                ld      b,a                     ; 145
                ld      a,e                     ; 150
                ld      ixl,a                   ; 155: the joystick
                and     0x40                    ; 165: left fire (low: down)
                or      b                       ; 173
                ld      e,a                     ; 178: T13's index
                out     (KEY_MODE),a            ; 183: the keypad, settled by the time it's read
                ld      ixh,0                   ; 195: presses start again
                jp      bank_1                  ; 208
bank_1:         outi                            ; sample B                  219
                outi
                outi
                in      a,(CTRL1)               ; 273: the keypad: its lines (* = 9), right fire
                out     (JOY_MODE),a            ; 285
                ld      h,T2 >> 8               ; 297
                ld      l,a                     ; 305
                ld      a,(hl)                  ; 310: 5 for *, 10 for right fire
                inc     h                       ; 318
                ld      l,e                     ; 323
                add     a,(hl)                  ; 328: + $E0, the direction, 10 for left fire
                ld      c,a                     ; 336
                ld      b,SEL >> 8              ; 341
                ld      a,(bc)                  ; 349: READ $8FE0 + code: the next bank, and the report
                sub     b                       ; 357: (the select's byte, $90: on time or late)
                sub     b                       ; 362
                sub     b                       ; 367: A = $90 - 3 * $8F: never 0
                ld      hl,WINDOW               ; 372
                ld      c,PSG                   ; 383
bank_exit:      jp      z,leave                 ; 391: never: the cart makes it a jp
                ld      d,PAGE >> 8             ; 402
                inc     iy                      ; 410
                jp      bank_2                  ; 422
bank_2:         nop                             ; 433
                NEXT                            ; 438

; the exit: silence the PSG, restart the BIOS: its header read is RESET
leave:          ld      a,0x9F
                out     (PSG),a
                ld      a,0xBF
                out     (PSG),a
                ld      a,0xDF
                out     (PSG),a
                ld      a,0xFF
                out     (PSG),a
                jp      0x0000

;=========================================================================
; megademo3.asm's, as it is
vdp_reg:        out     (VDP_CTRL),a
                ld      a,e
                or      0x80
                nop
                nop
                out     (VDP_CTRL),a
                ret

vdp_addr_write: ld      a,l
                out     (VDP_CTRL),a
                ld      a,h
                or      0x40
                nop
                out     (VDP_CTRL),a
                ret

vdp_init:       ld      a,0x02
                ld      e,0
                call    vdp_reg
                ld      a,0xC0
                ld      e,1
                call    vdp_reg
                ld      a,0x06
                ld      e,2
                call    vdp_reg
                ld      a,0xFF
                ld      e,3
                call    vdp_reg
                ld      a,0x03
                ld      e,4
                call    vdp_reg
                ld      a,0x36
                ld      e,5
                call    vdp_reg
                ld      a,0x07
                ld      e,6
                call    vdp_reg
                ld      a,0x01
                ld      e,7
                call    vdp_reg
                ld      hl,0x1B00
                call    vdp_addr_write
                ld      a,0xD0
                out     (VDP_DATA),a
                ld      hl,0x1800
                call    vdp_addr_write
                ld      d,3
1:              ld      e,0
2:              ld      a,e
                out     (VDP_DATA),a
                nop
                nop
                nop
                inc     e
                jr      nz,2B
                dec     d
                jr      nz,1B
                ret

psg_init:       ld      hl,pseq
                ld      b,10
1:              push    bc
                ld      a,(hl)
                inc     hl
                out     (PSG),a
                ld      b,4
2:              djnz    2B
                pop     bc
                djnz    1B
                ret
pseq:           DB      0x9F,0xBF,0xDF,0xFF
                DB      0x81,0x00
                DB      0xA1,0x00
                DB      0xC1,0x00

codeend:
                ASSERT  codeend <= T2
                ORG     T2                      ; (qgen.py fills T2 and T13)
                BLOCK   0x200, 0
                ORG     WSTEP
                DB      0x00                    ; L
                BLOCK   0x40, 0x90              ; the selects: H, and "sub b"
                SAVEBIN "quiet_av2.bin",0x8000,0x1000
