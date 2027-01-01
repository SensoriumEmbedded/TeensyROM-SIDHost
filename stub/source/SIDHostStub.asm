; SPDX-License-Identifier: MIT
;
; The C64 half of the SID host extension (host/): an 8 KB
; cartridge the host serves at $8000 while the tune plays on the Teensy.
;
; It draws nothing and plays nothing. The host writes the SID and the screen
; by DMA; this program only keeps the machine in a state where that is safe
; and cheap, and passes the keyboard to the host:
;
;   - $01 = $37, so $D000-$DFFF is I/O and a DMA write to $D4xx reaches the SID
;     and one to $0400/$D800 reaches the screen.
;   - Interrupts are off once it has started: the host scans the keyboard
;     itself through CIA 1 while the 6510 is held. The KERNAL's key scan reads
;     for long stretches with no write between, and a hold can only start on a
;     read right after a write (the DMA engine's safe-assert rule), so the scan
;     delayed holds past their lead.
;   - The loop alternates a store and a load, so a hold can start within 11
;     cycles.
;   - The loop runs from RAM, not from the cartridge. A cartridge read is the
;     PHI2 interrupt's longest path (it drives the bus until the data hold
;     time), and every cycle it spends there is taken from the emulator.
;   - RESTORE does nothing. The KERNAL's NMI handler would start this cartridge
;     over, or, finding none (the host serves the cartridge only while it needs
;     the bus) and RUN/STOP held, go to BASIC: either way the host would go on
;     drawing over a screen that was no longer its own.
;
; The cartridge is never switched off: after the copy nothing reads it, writes
; to $8000-$9FFF still reach RAM, and the VIC sees RAM there, so every VIC bank
; stays usable for the host's visuals.
;
; The character ROM's first set (upper case and graphics) is copied to
; CHARRAM, where the host's scope view points the VIC ($D018 = $18). There
; screen codes $00-$3F keep their ROM shapes for the view's text, and the host
; redraws $40-$FF as plot cells by DMA.
;
; In the cassette buffer (SIDHost.ino's Stub constants must match):
;   $033F  $A5 once this program has finished initializing
;   $0340  scratch for the loop's store
;   $0341  0; anything else and the loop jumps through $0342. The host writes the
;          vector first and this byte in a transfer of its own, so the loop never
;          sees one without the other.
;   $0342  the vector
;   $0344  the main loop and the NMI's RTI, copied here from the cartridge

MBREADY    = $033F
SCRATCH    = $0340
GOFLAG     = $0341
GOVEC      = $0342
LOOPADDR   = $0344
READY      = $A5

CHARROM    = $D000
CHARRAM    = $2000
SRC        = $FB                ; zero-page pointers for the copy
DST        = $FD

COLOR      = $0286
NMIVEC     = $0318
CIA1ICR    = $DC0D

IOINIT     = $FDA3
RAMTAS     = $FD50
RESTOR     = $FD15
CINT       = $FF5B
CHROUT     = $FFD2

* = $8000
        !word coldstart          ; cold start
        !word coldstart          ; warm start (RUN/STOP+RESTORE): start over
        !byte $C3, $C2, $CD, $38, $30    ; CBM80

coldstart:
        sei
        ldx #$FF
        txs
        cld
        ; The KERNAL jumps straight here on finding the cartridge, before it has
        ; initialized anything, so the cartridge does it.
        jsr IOINIT
        jsr RAMTAS
        jsr RESTOR
        jsr CINT
        lda #$2F
        sta $00
        lda #$33                ; the character ROM at $D000 in place of I/O, interrupts off
        sta $01
        ldy #0
        sty SRC
        sty DST
        lda #>CHARROM
        sta SRC+1
        lda #>CHARRAM
        sta DST+1
        ldx #8                  ; 2 KB: the first character set
-       lda (SRC),y
        sta (DST),y
        iny
        bne -
        inc SRC+1
        inc DST+1
        dex
        bne -
        lda #$37
        sta $01
        lda #0
        sta $D020
        sta $D021
        sta GOFLAG
        lda #1
        sta COLOR
        ldx #0
-       lda banner,x
        beq +
        jsr CHROUT
        inx
        bne -
+       ldx #looplen-1
-       lda loopsrc,x
        sta LOOPADDR,x
        dex
        bpl -
        lda #<nmi
        sta NMIVEC
        lda #>nmi
        sta NMIVEC+1
        lda #$7F                ; CIA 1's interrupts off, one already raised dropped
        sta CIA1ICR
        lda CIA1ICR
        lda #READY
        sta MBREADY
        sei                     ; again: the banner's CHROUT ends with CLI
        jmp LOOPADDR

loopsrc:
!pseudopc LOOPADDR {
main:
        sta SCRATCH
        lda GOFLAG
        beq main
        jmp (GOVEC)
nmi:
        rti
}
looplen = * - loopsrc

; Shown until the host draws its own screen, so a host that never reaches
; the C64 is told from a stub that never started.
banner:
        !pet "sidhost", 13, 0
