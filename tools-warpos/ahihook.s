| hook_68k in src/sd-amigaos/sound.c
	.text
_hook68:
	movem.l	d2-d4/a3/a6,-(sp)
	move.l	16(a0),a3	| h_Data = shared
	move.l	(a3),a6		| AHIBase
	move.l	16(a3),d0	| what was queued last has just started, so all
	sub.l	20(a3),d0	| requests which ended before it are done
	move.l	d0,12(a3)
	clr.l	20(a3)
	tst.l	44(a3)		| more of the current request?
	jbne	2f
	move.l	8(a3),d0	| is there another one?
	cmp.l	4(a3),d0
	jbne	1f
	move.l	28(a3),d2	| no, silence
	move.l	32(a3),d3
	jbra	4f
1:	addq.l	#1,8(a3)
	move.l	24(a3),a0
	move.l	(a0)+,24(a3)
	move.l	(a0)+,40(a3)
	move.l	(a0)+,44(a3)
	move.l	(a0),d1
	moveq	#0,d0
	moveq	#0,d2
	jsr	-72(a6)		| AHI_SetFreq (0, freq, ctrl, 0)
2:	move.l	40(a3),d2
	move.l	36(a3),d3
	cmp.l	44(a3),d3
	jbcs	3f
	move.l	44(a3),d3	| the last piece
	addq.l	#1,16(a3)
	moveq	#1,d0
	move.l	d0,20(a3)
3:	add.l	d3,40(a3)
	sub.l	d3,44(a3)
4:	moveq	#0,d0
	moveq	#0,d1
	moveq	#0,d4
	jsr	-78(a6)		| AHI_SetSound (0, 0, d2, d3, ctrl, 0)
	movem.l	(sp)+,d2-d4/a3/a6
	moveq	#0,d0
	rts
