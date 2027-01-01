#ifndef EUAE_AMI_INPUT_H
#define EUAE_AMI_INPUT_H

enum { PAD_GREEN, PAD_YELLOW, PAD_PLAY, PAD_REVERSE, PAD_FORWARD, PAD_BUTTONS };

extern void ami_key (int code, int state);
extern void ami_pad_buttons (int buttons);
#endif
