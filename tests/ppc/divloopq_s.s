; dl(state): the 64-bit shift-and-subtract division loop of the compiler runtime (in 181 PowerPC binaries on GG:
; Photoshop CS2's filters, AltiVecCore, Office 2004, SimCity 4), run on r0 r3-r10 / ctr / xer / cr from state[0..11]
; and stored back. Behistun's JIT runs this loop natively (jit_divloop).
	.text
	.globl _dl
_dl:
	mr r11,r3
	lwz r0,0(r11)
	lwz r4,8(r11)
	lwz r5,12(r11)
	lwz r6,16(r11)
	lwz r7,20(r11)
	lwz r8,24(r11)
	lwz r9,28(r11)
	lwz r10,32(r11)
	lwz r12,36(r11)
	mtctr r12
	lwz r12,40(r11)
	mtxer r12
	lwz r12,44(r11)
	mtcrf 0xff,r12
	lwz r3,4(r11)
L1:	adde r4,r4,r4
	adde r3,r3,r3
	adde r8,r8,r8
	adde r7,r7,r7
	subfc r0,r6,r8
	subfe. r9,r5,r7
	blt L2
	mr r8,r0
	mr r7,r9
	addic r0,r10,1
L2:	bdnz L1
	stw r0,0(r11)
	stw r3,4(r11)
	stw r4,8(r11)
	stw r5,12(r11)
	stw r6,16(r11)
	stw r7,20(r11)
	stw r8,24(r11)
	stw r9,28(r11)
	stw r10,32(r11)
	mfctr r12
	stw r12,36(r11)
	mfxer r12
	stw r12,40(r11)
	mfcr r12
	stw r12,44(r11)
	blr
