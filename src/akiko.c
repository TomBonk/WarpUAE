/* Modified for WarpUAE, 2026-12-30. See the git log or CHANGES-WarpUAE. */
/*
 * UAE - The Un*x Amiga Emulator
 *
 * CD32 Akiko emulation
 *
 * - C2P
 * - NVRAM
 * - CDROM
 *
 * Copyright 2001-2016 Toni Wilen
 *
 * This is the Akiko of WinUAE without its thread: the drive is an image file
 * (blkdev-image.c) which reads ahead by itself, so everything is done at once.
 */

#include "sysconfig.h"
#include "sysdeps.h"

#include "options.h"
#include "events.h"
#include "memory.h"
#include "custom.h"
#include "newcpu.h"
#include "cpu_timing.h"
#include "zfile.h"
#include "gui.h"
#include "savestate.h"
#include "cdimage.h"
#include "akiko.h"

// 43 48 49 4E 4F 4E 20 20 4F 2D 36 35 38 2D 32 20 32 34
#define FIRMWAREVERSION "CHINON  O-658-2 24"

int cd32_enabled;

#ifdef AKIKO_TRACE
static void trace (const char *what, const uae_u8 *p, int n)
{
    int i;

    write_log ("CD32 %s", what);
    for (i = 0; i < n; i++)
	write_log (" %02X", p[i]);
    write_log ("\n");
}
#else
# define trace(what, p, n)
#endif

extern uae_u8 *extendedkickmemory;

/*
 * CD32 1Kb NVRAM (EEPROM) emulation
 *
 * NVRAM chip is 24C08 CMOS EEPROM (1024x8 bits = 1Kb)
 * Chip interface is I2C (2 wire serial)
 * Akiko addresses used:
 * 0xb80030: bit 7 = SCL (clock), 6 = SDA (data)
 * 0xb80032: 0xb80030 data direction register (0 = input, 1 = output)
 */

#define NVRAM_SIZE 1024
enum { BITBANG_I2C_SDA, BITBANG_I2C_SCL };

static int nvram_dirty;		/* counts lines until it is saved */

#define NVRAM_PAGE_SIZE 16

typedef enum {
    STOPPED = 0,
    SENDING_BIT7,
    SENDING_BIT6,
    SENDING_BIT5,
    SENDING_BIT4,
    SENDING_BIT3,
    SENDING_BIT2,
    SENDING_BIT1,
    SENDING_BIT0,
    WAITING_FOR_ACK,
    RECEIVING_BIT7,
    RECEIVING_BIT6,
    RECEIVING_BIT5,
    RECEIVING_BIT4,
    RECEIVING_BIT3,
    RECEIVING_BIT2,
    RECEIVING_BIT1,
    RECEIVING_BIT0,
    SENDING_ACK,
    SENT_NACK
} bitbang_i2c_state_t;

typedef enum {
	I2C_DEVICEADDR,
	I2C_WORDADDR,
	I2C_DATA
} eeprom_state;

struct bitbang_i2c_interface {
    bitbang_i2c_state_t state;
    int last_data;
    int last_clock;
    int device_out;
    uae_u8 buffer;
    int current_addr;
	uae_u8 device_address, device_address_mask;

	eeprom_state estate;
	int eeprom_addr;
	int size;
	int write_offset;
	int addressbitmask;
	uae_u8 *memory;
	

};

static void nvram_write (struct bitbang_i2c_interface *i2c, int offset, int len)
{
	nvram_dirty = 1;
}

static void bitbang_i2c_enter_stop(struct bitbang_i2c_interface *i2c)
{
	if (i2c->write_offset >= 0) {
		int len = i2c->size - i2c->write_offset;
		if (len > 16) {
			len = 16;
		}
		if (len > 0) {
			nvram_write(i2c, i2c->write_offset, len);
		}
		if (len < 16) {
			nvram_write(i2c, 0, 16 - len);
		}
	}
	i2c->write_offset = -1;
    i2c->current_addr = -1;
    i2c->state = STOPPED;
	i2c->estate = I2C_DEVICEADDR;
}

/* Set device data pin.  */
static int bitbang_i2c_ret(struct bitbang_i2c_interface *i2c, int level)
{
    i2c->device_out = level;
    //DPRINTF("%d %d %d\n", i2c->last_clock, i2c->last_data, i2c->device_out);
    return level & i2c->last_data;
}

/* Leave device data pin unodified.  */
static int bitbang_i2c_nop(struct bitbang_i2c_interface *i2c)
{
    return bitbang_i2c_ret(i2c, i2c->device_out);
}

/* Returns data line level.  */
static int eeprom_i2c_set(void *fdv, int line, int level)
{
	struct bitbang_i2c_interface *i2c = fdv;
    int data;

    if (line == BITBANG_I2C_SDA) {
		if (level < 0)
			level = i2c->last_data;
        if (level == i2c->last_data) {
            return bitbang_i2c_nop(i2c);
        }
        i2c->last_data = level;
        if (i2c->last_clock == 0) {
            return bitbang_i2c_nop(i2c);
        }
        if (level == 0) {
			/* START condition.  */
            i2c->state = SENDING_BIT7;
            i2c->current_addr = -1;
        } else {
            /* STOP condition.  */
            bitbang_i2c_enter_stop(i2c);
        }
        return bitbang_i2c_ret(i2c, 1);
    } else {
		if (level < 0)
			level = i2c->last_clock;
	}

    data = i2c->last_data;
    if (i2c->last_clock == level) {
        return bitbang_i2c_nop(i2c);
    }
    i2c->last_clock = level;
    if (level == 0) {
        /* State is set/read at the start of the clock pulse.
           release the data line at the end.  */
        return bitbang_i2c_ret(i2c, 1);
    }
    switch (i2c->state) {
    case STOPPED:
    case SENT_NACK:
        return bitbang_i2c_ret(i2c, 1);

	// Writing to EEPROM
	case SENDING_BIT7:
	case SENDING_BIT6:
	case SENDING_BIT5:
	case SENDING_BIT4:
	case SENDING_BIT3:
	case SENDING_BIT2:
	case SENDING_BIT1:
	case SENDING_BIT0:
        i2c->buffer = (i2c->buffer << 1) | data;
        /* will end up in WAITING_FOR_ACK */
        i2c->state = (bitbang_i2c_state_t)((int)i2c->state + 1);
        return bitbang_i2c_ret(i2c, 1);

    case WAITING_FOR_ACK:
		if (i2c->estate == I2C_DEVICEADDR) {
            i2c->current_addr = i2c->buffer;
			if ((i2c->current_addr & i2c->device_address_mask) != i2c->device_address) {
				write_log ("I2C WARNING: device address != %02x\n", i2c->device_address);
				i2c->state = STOPPED;
				return bitbang_i2c_ret(i2c, 0);
			}
			if (i2c->current_addr & 1) {
				i2c->estate = I2C_DATA;
			} else {
				i2c->estate = I2C_WORDADDR;
				i2c->eeprom_addr = ((i2c->buffer >> 1) & i2c->addressbitmask) << 8;
			}
		} else if (i2c->estate == I2C_WORDADDR) {
			i2c->estate = I2C_DATA;
			i2c->eeprom_addr &= i2c->addressbitmask << 8;
			i2c->eeprom_addr |= i2c->buffer;
		} else if (!(i2c->current_addr & 1)) {
			if (i2c->write_offset < 0)
				i2c->write_offset = i2c->eeprom_addr;
			i2c->memory[i2c->eeprom_addr] = i2c->buffer;
			i2c->eeprom_addr = (i2c->eeprom_addr & ~(NVRAM_PAGE_SIZE - 1)) | ((i2c->eeprom_addr + 1) & (NVRAM_PAGE_SIZE - 1));
        }
        if (i2c->current_addr & 1) {
            i2c->state = RECEIVING_BIT7;
        } else {
            i2c->state = SENDING_BIT7;
        }
        return bitbang_i2c_ret(i2c, 0);

	// Reading from EEPROM
    case RECEIVING_BIT7:
		i2c->buffer = i2c->memory[i2c->eeprom_addr];
		//i2c->buffer = i2c_recv(i2c->bus);
		i2c->eeprom_addr++;
		i2c->eeprom_addr &= i2c->size - 1;
        /* Fall through... */
    case RECEIVING_BIT6:
    case RECEIVING_BIT5:
    case RECEIVING_BIT4:
    case RECEIVING_BIT3:
    case RECEIVING_BIT2:
    case RECEIVING_BIT1:
    case RECEIVING_BIT0:
        data = i2c->buffer >> 7;
        /* will end up in SENDING_ACK */
        i2c->state = (bitbang_i2c_state_t)((int)i2c->state + 1);
        i2c->buffer <<= 1;
        return bitbang_i2c_ret(i2c, data);

    case SENDING_ACK:
        i2c->state = RECEIVING_BIT7;
        if (data != 0) {
			i2c->state = SENT_NACK;
            //i2c_nack(i2c->bus);
        } else {
			;
		}
        return bitbang_i2c_ret(i2c, 1);
    }
    abort();
}


static uae_u8 cd32_nvram[NVRAM_SIZE];
static struct bitbang_i2c_interface cd32_eeprom;
static uae_u8 cd32_i2c_direction;
static int cd32_i2c_data_scl, cd32_i2c_data_sda;

static void nvram_save (void)
{
    struct zfile *f;

    nvram_dirty = 0;
    if (!currprefs.flashfile[0])
	return;
    if (!(f = zfile_fopen (currprefs.flashfile, "wb"))) {
	write_log ("CD32: cannot write %s\n", currprefs.flashfile);
	return;
    }
    zfile_fwrite (cd32_nvram, 1, NVRAM_SIZE, f);
    zfile_fclose (f);
}

static void nvram_read (void)
{
    struct zfile *f;

    if (nvram_dirty)
	nvram_save ();
    cd32_i2c_data_scl = cd32_i2c_data_sda = 1;
    cd32_i2c_direction = 0;
    memset (cd32_nvram, 0, NVRAM_SIZE);
    if (strcmp (currprefs.flashfile, changed_prefs.flashfile))
	strcpy (currprefs.flashfile, changed_prefs.flashfile);
    if (currprefs.flashfile[0] && (f = zfile_fopen (currprefs.flashfile, "rb"))) {
	zfile_fread (cd32_nvram, 1, NVRAM_SIZE, f);
	zfile_fclose (f);
    }
    memset (&cd32_eeprom, 0, sizeof cd32_eeprom);
    cd32_eeprom.last_data = cd32_eeprom.last_clock = cd32_eeprom.device_out = 1;
    cd32_eeprom.write_offset = -1;
    cd32_eeprom.memory = cd32_nvram;
    cd32_eeprom.size   = NVRAM_SIZE;
    cd32_eeprom.addressbitmask = NVRAM_SIZE / 256 - 1;
    cd32_eeprom.device_address = 0xa0;
    cd32_eeprom.device_address_mask = 0xf0;
}

static void akiko_nvram_write (int offset, uae_u32 v)
{
    if (offset == 0) {
	cd32_i2c_data_scl = !(cd32_i2c_direction & 0x80) || (v & 0x80);
	eeprom_i2c_set (&cd32_eeprom, BITBANG_I2C_SCL, cd32_i2c_data_scl);
	cd32_i2c_data_sda = !(cd32_i2c_direction & 0x40) || (v & 0x40);
	eeprom_i2c_set (&cd32_eeprom, BITBANG_I2C_SDA, cd32_i2c_data_sda);
    } else if (offset == 2)
	cd32_i2c_direction = v;
}

static uae_u32 akiko_nvram_read (int offset)
{
    uae_u32 v = 0;

    if (offset == 0) {
	v |= eeprom_i2c_set (&cd32_eeprom, BITBANG_I2C_SCL, cd32_i2c_data_scl) ? 0x80 : 0;
	v |= eeprom_i2c_set (&cd32_eeprom, BITBANG_I2C_SDA, cd32_i2c_data_sda) ? 0x40 : 0;
    } else if (offset == 2)
	v = cd32_i2c_direction;
    return v;
}

/* CD32 Chunky to Planar hardware emulation
 * Akiko addresses used:
 * 0xb80038-0xb8003b
 */

static uae_u32 akiko_buffer[8];
static int akiko_read_offset, akiko_write_offset;
static uae_u32 akiko_result[8];

/* Optimised Chunky-to-Planar algorithm by Mequa */
static uae_u32 akiko_precalc_shift[32];
static uae_u32 akiko_precalc_bytenum[32][8];
static void akiko_c2p_precalculate(void)
{
	uae_u32 i, j;
	for (i = 0; i < 32; i++) {
		akiko_precalc_shift[i] = 1 << i;
		for (j = 0; j < 8; j++) {
			akiko_precalc_bytenum[i][j] = (i >> 3) + ((7 - j) << 2);
		}
	}
}

static void akiko_c2p_do(void)
{
	int i;

	for (i = 0; i < 8; i++) {
		akiko_result[i]    =  (((akiko_buffer[0] & akiko_precalc_shift[i])    != 0) << (akiko_precalc_bytenum[i][0])   )
				    	   |  (((akiko_buffer[1] & akiko_precalc_shift[i])    != 0) << (akiko_precalc_bytenum[i][1])   )
				    	   |  (((akiko_buffer[2] & akiko_precalc_shift[i])    != 0) << (akiko_precalc_bytenum[i][2])   )
				    	   |  (((akiko_buffer[3] & akiko_precalc_shift[i])    != 0) << (akiko_precalc_bytenum[i][3])   )
				    	   |  (((akiko_buffer[4] & akiko_precalc_shift[i])    != 0) << (akiko_precalc_bytenum[i][4])   )
				    	   |  (((akiko_buffer[5] & akiko_precalc_shift[i])    != 0) << (akiko_precalc_bytenum[i][5])   )
				    	   |  (((akiko_buffer[6] & akiko_precalc_shift[i])    != 0) << (akiko_precalc_bytenum[i][6])   )
				    	   |  (((akiko_buffer[7] & akiko_precalc_shift[i])    != 0) << (akiko_precalc_bytenum[i][7])   )
						   |  (((akiko_buffer[0] & akiko_precalc_shift[i+8])  != 0) << (akiko_precalc_bytenum[i+8][0]) )
				    	   |  (((akiko_buffer[1] & akiko_precalc_shift[i+8])  != 0) << (akiko_precalc_bytenum[i+8][1]) )
				    	   |  (((akiko_buffer[2] & akiko_precalc_shift[i+8])  != 0) << (akiko_precalc_bytenum[i+8][2]) )
				    	   |  (((akiko_buffer[3] & akiko_precalc_shift[i+8])  != 0) << (akiko_precalc_bytenum[i+8][3]) )
				    	   |  (((akiko_buffer[4] & akiko_precalc_shift[i+8])  != 0) << (akiko_precalc_bytenum[i+8][4]) )
				    	   |  (((akiko_buffer[5] & akiko_precalc_shift[i+8])  != 0) << (akiko_precalc_bytenum[i+8][5]) )
				    	   |  (((akiko_buffer[6] & akiko_precalc_shift[i+8])  != 0) << (akiko_precalc_bytenum[i+8][6]) )
				    	   |  (((akiko_buffer[7] & akiko_precalc_shift[i+8])  != 0) << (akiko_precalc_bytenum[i+8][7]) )
						   |  (((akiko_buffer[0] & akiko_precalc_shift[i+16]) != 0) << (akiko_precalc_bytenum[i+16][0]))
				    	   |  (((akiko_buffer[1] & akiko_precalc_shift[i+16]) != 0) << (akiko_precalc_bytenum[i+16][1]))
				    	   |  (((akiko_buffer[2] & akiko_precalc_shift[i+16]) != 0) << (akiko_precalc_bytenum[i+16][2]))
				    	   |  (((akiko_buffer[3] & akiko_precalc_shift[i+16]) != 0) << (akiko_precalc_bytenum[i+16][3]))
				    	   |  (((akiko_buffer[4] & akiko_precalc_shift[i+16]) != 0) << (akiko_precalc_bytenum[i+16][4]))
				    	   |  (((akiko_buffer[5] & akiko_precalc_shift[i+16]) != 0) << (akiko_precalc_bytenum[i+16][5]))
				    	   |  (((akiko_buffer[6] & akiko_precalc_shift[i+16]) != 0) << (akiko_precalc_bytenum[i+16][6]))
				    	   |  (((akiko_buffer[7] & akiko_precalc_shift[i+16]) != 0) << (akiko_precalc_bytenum[i+16][7]))
						   |  (((akiko_buffer[0] & akiko_precalc_shift[i+24]) != 0) << (akiko_precalc_bytenum[i+24][0]))
				    	   |  (((akiko_buffer[1] & akiko_precalc_shift[i+24]) != 0) << (akiko_precalc_bytenum[i+24][1]))
				    	   |  (((akiko_buffer[2] & akiko_precalc_shift[i+24]) != 0) << (akiko_precalc_bytenum[i+24][2]))
				    	   |  (((akiko_buffer[3] & akiko_precalc_shift[i+24]) != 0) << (akiko_precalc_bytenum[i+24][3]))
				    	   |  (((akiko_buffer[4] & akiko_precalc_shift[i+24]) != 0) << (akiko_precalc_bytenum[i+24][4]))
				    	   |  (((akiko_buffer[5] & akiko_precalc_shift[i+24]) != 0) << (akiko_precalc_bytenum[i+24][5]))
				    	   |  (((akiko_buffer[6] & akiko_precalc_shift[i+24]) != 0) << (akiko_precalc_bytenum[i+24][6]))
				    	   |  (((akiko_buffer[7] & akiko_precalc_shift[i+24]) != 0) << (akiko_precalc_bytenum[i+24][7]));
	}
}

static void akiko_c2p_write(int offset, uae_u32 v)
{
	if (offset == 3)
		akiko_buffer[akiko_write_offset] = 0;
	akiko_buffer[akiko_write_offset] |= v << ( 8 * (3 - offset));
	if (offset == 0) {
		akiko_write_offset++;
		akiko_write_offset &= 7;
	}
	akiko_read_offset = -1;
}

static uae_u32 akiko_c2p_read(int offset)
{
	uae_u32 v;

	if (akiko_read_offset < 0) {
		akiko_c2p_do();
		akiko_read_offset = 0;
	}
	akiko_write_offset = 0;
	v = akiko_result[akiko_read_offset];
	return v >> (8 * (3 - offset));
}


/* CD32 CDROM hardware emulation
 * Akiko addresses used:
 * 0xb80004-0xb80028
 */

#define CDINTERRUPT_SUBCODE		0x80000000
#define CDINTERRUPT_DRIVEXMIT	0x40000000 /* not used by ROM. PIO mode. */
#define CDINTERRUPT_DRIVERECV	0x20000000 /* not used by ROM. PIO mode. */
#define CDINTERRUPT_RXDMADONE	0x10000000
#define CDINTERRUPT_TXDMADONE	0x08000000
#define CDINTERRUPT_PBX			0x04000000
#define CDINTERRUPT_OVERFLOW	0x02000000

#define CDFLAG_SUBCODE			0x80000000 // 31
#define CDFLAG_TXD				0x40000000 // 30
#define CDFLAG_RXD				0x20000000 // 29
#define CDFLAG_CAS				0x10000000 // 28
#define CDFLAG_PBX				0x08000000 // 27
#define CDFLAG_ENABLE			0x04000000 // 26
#define CDFLAG_RAW				0x02000000 // 25
#define CDFLAG_MSB				0x01000000 // 24 
#define CDFLAG_NTSC				0x00800000 // 23

#define CDS_ERROR 0x80
#define CDS_PLAYING 0x08
#define CDS_PLAYEND 0x00

#define CH_ERR_BADCOMMAND       0x80 // %10000000
#define CH_ERR_CHECKSUM         0x88 // %10001000
#define CH_ERR_DRAWERSTUCK      0x90 // %10010000
#define CH_ERR_DISKUNREADABLE   0x98 // %10011000
#define CH_ERR_INVALIDADDRESS   0xa0 // %10100000
#define CH_ERR_WRONGDATA        0xa8 // %10101000
#define CH_ERR_FOCUSERROR       0xc8 // %11001000
#define CH_ERR_SPINDLEERROR     0xd0 // %11010000
#define CH_ERR_TRACKINGERROR    0xd8 // %11011000
#define CH_ERR_SLEDERROR        0xe0 // %11100000
#define CH_ERR_TRACKJUMP        0xe8 // %11101000
#define CH_ERR_ABNORMALSEEK     0xf0 // %11110000
#define CH_ERR_NODISK           0xf8 // %11111000


static int subcodecounter;

static uae_u32 cdrom_intreq, cdrom_intena;
static uae_u8 cdrom_subcodeoffset;
static uae_u32 cdrom_addressdata, cdrom_addressmisc;
static uae_u32 subcode_address, cdrx_address, cdtx_address;
static uae_u32 cdrom_flags;
static uae_u32 cdrom_pbx;

static uae_u8 cdcomtxinx; /* 0x19 */
static uae_u8 cdcomrxinx; /* 0x1a */
static uae_u8 cdcomtxcmp; /* 0x1d */
static uae_u8 cdcomrxcmp; /* 0x1f */
static uae_u8 cdrom_result_buffer[32];
static uae_u8 cdrom_command_buffer[32];
static uae_u8 cdrom_command;
static uae_u8 cdrom_last_rx;

static int cdrom_toc_counter;
static struct cdimage_toc toc;

static int cdrom_disk, cdrom_paused, cdrom_playing, cdrom_audiostatus;
static int cdrom_command_active;
static int cdrom_command_length;
static int cdrom_checksum_error, cdrom_unknown_command;
static int cdrom_data_offset = -1, cdrom_speed, cdrom_sector_counter;
static int cdrom_current_sector, cdrom_seek_delay;
static int cdrom_audiotimeout;
static int cdrom_led;
static int cdrom_receive_length, cdrom_receive_offset;
static int cd_initialized;
static int cdrom_tx_dma_delay, cdrom_rx_dma_delay;
static uae_u8 cdrom_door = 1;
static int mediachanged, mediacheckcounter;
static int disc_id = -1;	/* cdimage_id() when it was last looked at */

static uae_u8 frombcd (uae_u8 v)
{
    return (v >> 4) * 10 + (v & 15);
}

static uae_u8 tobcd (uae_u8 v)
{
    return ((v / 10) << 4) | (v % 10);
}

static int fromlongbcd (const uae_u8 *p)
{
    return (frombcd (p[0]) << 16) | (frombcd (p[1]) << 8) | frombcd (p[2]);
}

/* convert minutes, seconds and frames -> logical sector number */
static int msf2lsn (int msf)
{
    return ((msf >> 16) & 255) * 60 * 75 + ((msf >> 8) & 255) * 75 + (msf & 255) - 150;
}

/* convert logical sector number -> minutes, seconds and frames */
static int lsn2msf (int sectors)
{
    sectors += 150;
    return ((sectors / (75 * 60)) << 16) | (((sectors / 75) % 60) << 8) | (sectors % 75);
}

void rethink_akiko (void)
{
    if (cdrom_intreq & cdrom_intena)
	INTREQ_0 (0x8000 | 0x0008);
}

static void set_status (uae_u32 status)
{
    cdrom_intreq |= status;
    rethink_akiko ();
}

static void cdaudiostop (void)
{
    cdrom_audiostatus = 0;
    cdrom_audiotimeout = 0;
    cdrom_paused = 0;
    cdrom_playing = 0;
    cdimage_pause (0);
    cdimage_stop ();
}

/* What does the drive do? */
static void check_audio (void)
{
    int status = cdimage_status ();

    if (!cdrom_playing || cdrom_audiostatus == status)
	return;
    if (status == CDIMAGE_PLAYING)
	cdrom_audiotimeout = 1;
    else if (status != CDIMAGE_PAUSED)
	cdrom_audiotimeout = -1;
    cdrom_audiostatus = status;
}

static int last_play_end;

static int cd_play_audio (int startlsn, int endlsn, int scan)
{
    if (!toc.tracks)
	return 0;
    if (cdimage_is_data (startlsn)) {
	int i;

	if (cdimage_is_data (startlsn + 150)) {
	    write_log ("CD32: tried to play a data track\n");
	    for (i = 0; i < toc.tracks && toc.start[i] <= startlsn; i++)
		;
	    if (i == toc.tracks)
		return 0;
	    startlsn = toc.start[i];
	    endlsn   = toc.start[i + 1];
	} else
	    startlsn += 150;
    }
    last_play_end = endlsn;
    cdrom_audiotimeout = 10;
    cdrom_audiostatus  = 0;
    cdrom_paused = 0;
    return cdimage_play (startlsn, endlsn);
}

static int last_play_pos;

/* read qcode */
static void cd_qcode (uae_u8 *d)
{
    uae_u8 q[12];

    if (d)
	memset (d, 0, 11);
    last_play_pos = 0;
    if (cdrom_audiostatus != CDIMAGE_PLAYING && cdrom_audiostatus != CDIMAGE_PAUSED)
	return;
    last_play_pos = cdimage_position ();
    if (!d)
	return;
    cdimage_subq (last_play_pos, q);
    memcpy (d + 1, q, 10);
    d[7] = 0;
    if (toc.start[toc.tracks] - last_play_pos < 10) {
	/* Make sure end of disc position is not missed. */
	int msf = lsn2msf (toc.start[toc.tracks]);
	d[8]  = tobcd (msf >> 16);
	d[9]  = tobcd (msf >> 8);
	d[10] = tobcd (msf);
    }
}

/* read toc */
static void get_cdrom_toc (void)
{
    cdrom_toc_counter = -1;
    cdimage_get_toc (&toc);
}

static int toc_points (void)
{
    return toc.tracks ? toc.tracks + 3 : 0;
}

/* A0, the tracks, A1 and A2 */
static void toc_entry (int n, uae_u8 *d)
{
    int track = n < 1 ? 0 : n > toc.tracks ? toc.tracks - 1 : n - 1;
    int msf;

    memset (d, 0, 13);
    d[1] = 1 | ((toc.data[track] ? 4 : 0) << 4);
    if (n == 0) {
	d[3] = 0xa0;
	msf  = 1 << 16;
    } else if (n <= toc.tracks) {
	d[3] = tobcd (n);
	msf  = lsn2msf (toc.start[n - 1]);
    } else if (n == toc.tracks + 1) {
	d[3] = 0xa1;
	msf  = toc.tracks << 16;
    } else {
	d[3] = 0xa2;
	msf  = lsn2msf (toc.start[toc.tracks]);
    }
    d[8]  = tobcd (msf >> 16);
    d[9]  = tobcd (msf >> 8);
    d[10] = tobcd (msf);
}

static int lastmediastate;
static void check_media (void);

static int cdrom_can_return_data(void)
{
	if (cdrom_receive_length > 0)
		return 0;
	return 1;
}

static int cdrom_start_return_data (int len)
{
	if (!cdrom_can_return_data())
		return 0;
	if (len <= 0)
		return -1;
	cdrom_receive_length = len;
	uae_u8 checksum = 0xff;
	for (int i = 0; i < cdrom_receive_length; i++) {
		checksum -= cdrom_result_buffer[i];
	}
	cdrom_result_buffer[cdrom_receive_length++] = checksum;
	trace ("out", cdrom_result_buffer, cdrom_receive_length);
	cdrom_receive_offset = 0;
	set_status(CDINTERRUPT_DRIVERECV);
	return 1;
}

/*
	RX DMA channel writes bytes to memory if DMA enabled, cdcomrxinx != cdcomrxcmp
	and there is data available from CDROM firmware code.
	
	Triggers CDINTERRUPT_RXDMADONE and stops transfer (even if there is
	more data available) when cdcomrxinx matches cdcomrxcmp
*/

static void cdrom_return_data (void)
{
	uae_u32 cmd_buf = cdrx_address;

	if (!cdrom_receive_length)
		return;
	if (!(cdrom_flags & CDFLAG_RXD))
		return;
	if (cdcomrxinx == cdcomrxcmp)
		return;
	if (cdrom_rx_dma_delay > 0)
		return;


	while (cdrom_receive_offset < cdrom_receive_length) {
		cdrom_last_rx = cdrom_result_buffer[cdrom_receive_offset];
		put_byte (cmd_buf + cdcomrxinx, cdrom_last_rx);
		cdcomrxinx++;
		cdrom_receive_offset++;
		if (cdcomrxinx == cdcomrxcmp) {
			set_status(CDINTERRUPT_RXDMADONE);
			break;
		}
	}
	if (cdrom_receive_offset == cdrom_receive_length) {
		cdrom_receive_length = 0;
		cdrom_receive_offset = 0;
		cdrom_intreq &= ~CDINTERRUPT_DRIVERECV;
		set_status(CDINTERRUPT_DRIVEXMIT);
	}
}

static int cdrom_command_led (void)
{
	int v = cdrom_command_buffer[1];

	cdrom_led = v & 1;
	if (cdrom_led)
		gui_cd_led (1);
	if (v & 0x80) { // result wanted?
		cdrom_result_buffer[0] = cdrom_command;
		cdrom_result_buffer[1] = cdrom_led;
		return 2;
	}
	return 0;
}


static int cdrom_command_media_status (void)
{
	cdrom_result_buffer[0] = 0x0a;
	cdrom_result_buffer[1] = cdrom_disk ? 0x01 : 0x00;
	return 2;
}

/* check if cd drive door is open or closed, return firmware info */
static int cdrom_command_status (void)
{
	cdrom_result_buffer[1] = cdrom_door;
	get_cdrom_toc ();
	/* firmware info */
	memcpy (cdrom_result_buffer + 2, FIRMWAREVERSION, sizeof FIRMWAREVERSION);
	cdrom_result_buffer[0] = cdrom_command;
	cd_initialized = 2;
	return 20;
}

/* return one TOC entry, each TOC entry repeats 3 times */
#define TOC_REPEAT 3
static int cdrom_return_toc_entry (void)
{
	cdrom_result_buffer[0] = 6;
	if (!toc.tracks) {
		cdrom_result_buffer[1] = CDS_ERROR | cdrom_door;
		return 15;
	}
	cdrom_result_buffer[1] = 0x0a; // unknown but real CD32 sets it
	toc_entry (cdrom_toc_counter / TOC_REPEAT, cdrom_result_buffer + 2);
	cdrom_result_buffer[6] = tobcd(99);
	cdrom_result_buffer[7] = tobcd(24 + cdrom_toc_counter / 75);
	cdrom_result_buffer[8] = tobcd(cdrom_toc_counter % 75);
	cdrom_toc_counter++;
	if (cdrom_toc_counter / TOC_REPEAT >= toc_points ())
		cdrom_toc_counter = -1;
	return 15;
}

static int checkerr (void)
{
	if (!cdrom_disk) {
		cdrom_result_buffer[1] = CH_ERR_NODISK | cdrom_door;
		return 1;
	}
	return 0;
}

static int cdrom_command_stop (void)
{
	cdrom_audiotimeout = 0;
	cdrom_result_buffer[0] = cdrom_command;
	if (checkerr ())
		return 2;
	cdrom_result_buffer[1] = 0;
	cdaudiostop ();
	return 2;
}

/* pause CD audio */
static int cdrom_command_pause (void)
{
	cdrom_audiotimeout = 0;
	cdrom_toc_counter = -1;
	cdrom_result_buffer[0] = cdrom_command;
	if (checkerr ())
		return 2;
	cdrom_result_buffer[1] = (cdrom_playing ? CDS_PLAYING : 0) | cdrom_door;
	if (cdrom_paused)
		return 2;
	cdrom_paused = 1;
	if (!cdrom_playing)
		return 2;
	cdimage_pause (1);
	return 2;
}

/* unpause CD audio */
static int cdrom_command_unpause (void)
{
	cdrom_result_buffer[0] = cdrom_command;
	if (checkerr ())
		return 2;
	cdrom_result_buffer[1] = (cdrom_playing ? CDS_PLAYING : 0) | cdrom_door;
	if (!cdrom_paused)
		return 2;
	cdrom_paused = 0;
	if (!cdrom_playing)
		return 2;
	cdimage_pause (0);
	return 2;
}

/* seek	head/play CD audio/read	data sectors */
static int cdrom_command_multi (void)
{
	int seekpos = msf2lsn (fromlongbcd (cdrom_command_buffer + 1));
	int endpos = msf2lsn (fromlongbcd (cdrom_command_buffer + 4));

	if (cdrom_playing)
		cdaudiostop ();
	cdrom_paused = 0;
	cdrom_speed = (cdrom_command_buffer[8] & 0x40) ? 2 : 1;
	cdrom_result_buffer[0] = cdrom_command;
	cdrom_result_buffer[1] = 0;
	if (!cdrom_disk) {
		cdrom_result_buffer[1] = 1; // no disk
		return 2;
	}

	if (cdrom_command_buffer[7] & 0x80) { /* data read */
		cdrom_data_offset = seekpos;
		cdrom_seek_delay = abs (cdrom_current_sector - cdrom_data_offset);
		if (cdrom_seek_delay < 100 || currprefs.cd_speed == 0) {
			cdrom_seek_delay = 1;
		} else {
			cdrom_seek_delay /= 1000;
			cdrom_seek_delay += 10;
			if (cdrom_seek_delay > 100)
				cdrom_seek_delay = 100;
		}
		cdrom_result_buffer[1] |= 0x02;
	} else { /* play audio */
		// offset 10, bit 2 set: don't send subchannel data
		if (seekpos < 0) {
			cdrom_toc_counter = 0;
		} else {
			cdrom_toc_counter = -1;
			cdrom_result_buffer[1] = 0x42; // play command starting?
			cdrom_playing = 1;
			if (!cd_play_audio (seekpos, endpos, 0)) {
				// play didn't start, report it in next status packet
				cdrom_audiotimeout = -3;
			}
		}
	}
	return 2;
}

static int cdrom_playend_notify (int status)
{
	cdrom_result_buffer[0] = 4;
	if (status < 0)
		cdrom_result_buffer[1] = CDS_ERROR; // error
	else if (status == 0)
		cdrom_result_buffer[1] = CDS_PLAYING | 2; // play started
	else
		cdrom_result_buffer[1] = CDS_PLAYEND; // play ended
	cdrom_result_buffer[1] |= cdrom_door;
	return 2;
}

/* return subq entry */
static int cdrom_command_subq (void)
{
	cdrom_result_buffer[0] = cdrom_command;
	cdrom_result_buffer[1] = 0;
	cd_qcode (cdrom_result_buffer + 2);
	return 15;
}

static const int command_lengths[] = { 1, 2, 1, 1, 12, 2, 1, 1, 4, 1, 2, -1, -1, -1, -1, -1 };

static int cdrom_add_command_byte(uae_u8 b)
{
	cdrom_command_buffer[cdrom_command_length++] = b;
	cdrom_command = cdrom_command_buffer[0];
	int cmd_len = command_lengths[cdrom_command & 0x0f];


	cdrom_checksum_error = 0;
	cdrom_unknown_command = 0;

	if (cmd_len < 0) {
		cdrom_unknown_command = 1;
		cdrom_command_active = 1;
		return 1;
	}

	if (cmd_len +  1 > cdrom_command_length)
		return 0;

	uae_u8 checksum = 0;

	for (int i = 0; i < cmd_len + 1; i++) {
		checksum += cdrom_command_buffer[i];
	}
	if (checksum != 0xff) {
		cdrom_checksum_error = 1;
		//activate_debugger ();
	}
	trace ("in ", cdrom_command_buffer, cmd_len + 1);
	cdrom_command_active = 1;
	cdrom_command_length = cmd_len;
	return 1;
}

/*
	TX DMA reads bytes from memory and sends them to
	CDROM hardware if TX DMA enabled, CDROM data transfer
	DMA not enabled and cdcomtxinx != cdcomtx.

	CDINTERRUPT_TXDMADONE triggered when cdromtxinx matches cdcomtx.
*/

static int can_send_command(void)
{
	if (!cd_initialized)
		return 0;
	if (cdrom_command_active)
		return 0;
	if (cdrom_receive_length)
		return 0;
	return 1;
}

static void cdrom_run_command (void)
{
	if (!(cdrom_flags & CDFLAG_TXD))
		return;
	if (cdrom_flags & CDFLAG_ENABLE)
		return;
	if (cdcomtxinx == cdcomtxcmp)
		return;
	if (cdrom_tx_dma_delay > 0)
		return;
	if (!can_send_command())
		return;

	uae_u8 b = get_byte(cdtx_address + cdcomtxinx);
	cdrom_add_command_byte(b);
	cdcomtxinx++;

	if (cdcomtxinx == cdcomtxcmp) {
		set_status(CDINTERRUPT_TXDMADONE);
	}
}

static void cdrom_run_command_run (void)
{
	int len;

	cdrom_command_length = 0;
	cdrom_command_active = 0;

	memset (cdrom_result_buffer, 0, sizeof (cdrom_result_buffer));

	if (cdrom_checksum_error || cdrom_unknown_command) {
		cdrom_result_buffer[0] = (cdrom_command & 0xf0) | 5;
		if (cdrom_checksum_error)
			cdrom_result_buffer[1] |= CH_ERR_CHECKSUM | cdrom_door;
		else if (cdrom_unknown_command)
			cdrom_result_buffer[1] |= CH_ERR_BADCOMMAND | cdrom_door;
		len = 2;
		cdrom_start_return_data (len);
		return;
	}

	switch (cdrom_command & 0x0f)
	{
	case 0:
		len = 1;
		cdrom_result_buffer[0] = cdrom_command;
		break;
	case 1:
		len = cdrom_command_stop ();
		break;
	case 2:
		len = cdrom_command_pause ();
		break;
	case 3:
		len = cdrom_command_unpause ();
		break;
	case 4:
		len = cdrom_command_multi ();
		break;
	case 5:
		len = cdrom_command_led ();
		break;
	case 6:
		len = cdrom_command_subq ();
		break;
	case 7:
		len = cdrom_command_status ();
		break;
	default:
		len = 0;
		break;
	}
	if (len == 0) {
		set_status(CDINTERRUPT_DRIVEXMIT);
		return;
	}
	cdrom_start_return_data (len);
}

#define SUB_CHANNEL_SIZE 96

/* As it comes from the disc: bit 7 of each byte is P, bit 6 is Q */
static void put_subcode (int sector)
{
    uae_u8 q[12], sub[SUB_CHANNEL_SIZE];
    int i;

    cdimage_subq (sector, q);
    for (i = 0; i < SUB_CHANNEL_SIZE; i++)
	sub[i] = (q[i >> 3] >> (7 - (i & 7))) & 1 ? 0x40 : 0;
    cdrom_subcodeoffset = cdrom_subcodeoffset >= 128 ? 0 : 128;
    for (i = 0; i < SUB_CHANNEL_SIZE; i++)
	put_byte (subcode_address + cdrom_subcodeoffset + i, sub[i]);
    put_long (subcode_address + cdrom_subcodeoffset + SUB_CHANNEL_SIZE, 0xffff0000);
    cdrom_subcodeoffset += 100;
    set_status (CDINTERRUPT_SUBCODE);
}

/* DMA transfer one CD sector */
static void cdrom_run_read (void)
{
	int sector, slot, i;
	uaecptr dst;
	uae_u8 buf[2352];

	if (!(cdrom_flags & CDFLAG_ENABLE))
		return;
	if (!cdrom_pbx)
		return;
	if (!(cdrom_flags & CDFLAG_PBX))
		return;
	if (cdrom_data_offset < 0)
		return;

	// always use highest available slot or Lotus 3 (Lotus Trilogy) fails to load
	for (slot = 15; !(cdrom_pbx & (1 << slot)); slot--)
		;
	sector = cdrom_current_sector = cdrom_data_offset + cdrom_sector_counter;
	if (!cdimage_is_data (sector) || !cdimage_read_raw (sector, buf))
		return;
	gui_cd_led (1);
	buf[0] = 0;
	buf[1] = 0;
	buf[2] = 0;
	buf[3] = cdrom_sector_counter & 31;
	dst = cdrom_addressdata + slot * 4096;
	if (valid_address (dst, 0xc00 + 73 * 2)) {
		uae_u8 *p = get_real_address (dst);
		memcpy (p, buf, 2352);
		memset (p + 0xc00, 0, 73 * 2);
	} else {
		for (i = 0; i < 2352; i++)
			put_byte (dst + i, buf[i]);
		for (i = 0; i < 73 * 2; i++)
			put_byte (dst + 0xc00 + i, 0);
	}
	cdrom_pbx &= ~(1 << slot);
	set_status (CDINTERRUPT_PBX);
	if (cdrom_flags & CDFLAG_SUBCODE)
		put_subcode (sector);
	cdrom_sector_counter++;
}



static void akiko_handler (int framesync)
{
	if (cdrom_receive_length)
		return;

	if (!cd_initialized) {
		// first status is always 0x0a if booted with CD inserted
		check_media ();
		mediachanged = 0;
		if (cdrom_disk)
			cdrom_start_return_data(cdrom_command_media_status());
		cd_initialized = 1;
		return;
	}

	if (cd_initialized < 2)
		return;

	if (mediachanged) {
		if (cdrom_can_return_data()) {
			cdrom_start_return_data (cdrom_command_media_status ());
			mediachanged = 0;
			get_cdrom_toc ();
			/* do not remove! first try may fail */
			get_cdrom_toc ();
		}
		return;
	}
	if (cdrom_audiotimeout > 1)
		cdrom_audiotimeout--;
	if (cdrom_audiotimeout == 1 && cdrom_can_return_data()) { // play start
		if (!cdrom_playing)
			cdrom_playing = 1;
		if (cdrom_playing == 1)
			cdrom_start_return_data (cdrom_playend_notify (0));
		cdrom_playing = 2;
		cdrom_audiotimeout = 0;
	}
	if (cdrom_audiotimeout == -1) { // play finished (or disk end)
		if (cdrom_playing) {
			cdaudiostop ();
			cdrom_audiotimeout = -2;
		} else {
			cdrom_audiotimeout = 0;
		}
	}
	if (cdrom_audiotimeout == -2 && cdrom_can_return_data()) { // play end notification
		cdrom_start_return_data (cdrom_playend_notify (1));
		cdrom_audiotimeout = 0;
	}
	 // play didn't start notification (illegal address)
	if (cdrom_audiotimeout == -3 && cdrom_can_return_data()) { // return error status
		cdrom_start_return_data (cdrom_playend_notify (-1));
		cdrom_audiotimeout = 0;
	}

	/* one toc entry / frame */
	if (cdrom_toc_counter >= 0 && !cdrom_command_active && framesync && cdrom_can_return_data()) {
		cdrom_start_return_data (cdrom_return_toc_entry ());
	}
}

static void akiko_internal (void)
{
		cdrom_return_data ();
	cdrom_run_command ();
	if (cdrom_command_active > 0) {
		cdrom_command_active--;
		if (!cdrom_command_active)
			cdrom_run_command_run ();
	}
}



static void check_media (void)
{
    int media = cdimage_media ();

    if (media && disc_id != cdimage_id () && lastmediastate > 0)
	media = 0;		/* another disc: the old one has to go first */
    disc_id = cdimage_id ();
    if (media != lastmediastate) {
	write_log ("CD32: media changed = %d\n", media);
	lastmediastate = cdrom_disk = media;
	mediachanged = 1;
	cdaudiostop ();
    }
}

void AKIKO_hsync_handler (void)
{
    static int framecounter1, framecounter2;	/* in 1/75 lines */
    int framesync = 0, step = 75 * cdrom_speed, rate = (int) maxvpos * vblank_hz;

    if (!cd32_enabled)
	return;

    framecounter1 -= step;
    if (framecounter1 <= 0) {
	if (cdrom_seek_delay <= 0)
	    cdrom_run_read ();
	else
	    cdrom_seek_delay--;
	framecounter1 = currprefs.cd_speed == 0 ? 1 : framecounter1 + rate;
    }
    framecounter2 -= step;
    if (framecounter2 <= 0) {
	framecounter2 += rate;
	framesync = 1;
	check_audio ();
    }

    if (cdrom_tx_dma_delay > 0)
	cdrom_tx_dma_delay--;
    if (cdrom_rx_dma_delay > 0)
	cdrom_rx_dma_delay--;

    if (--subcodecounter <= 0) {
	if ((cdrom_flags & CDFLAG_SUBCODE) && cdrom_playing && cdimage_status () == CDIMAGE_PLAYING)
	    put_subcode (cdimage_position ());
	subcodecounter = rate / step - 5;
    }

    if (--mediacheckcounter <= 0) {
	mediacheckcounter = 312 * 50;
	check_media ();
    }
    if (nvram_dirty && ++nvram_dirty > 312 * 50)
	nvram_save ();

    akiko_internal ();
    akiko_handler (framesync);
}

STATIC_INLINE uae_u8 akiko_get_long (uae_u32 v, int offset)
{
	return v >> ((3 - offset) * 8);
}

STATIC_INLINE void akiko_put_long (uae_u32 *p, int offset, int v)
{
	*p &= ~(0xff << ((3 - offset) * 8));
	*p |= v << ((3 - offset) * 8);
}

static uae_u32 akiko_lget (uaecptr) REGPARAM;
static uae_u32 akiko_wget (uaecptr) REGPARAM;
static uae_u32 akiko_bget (uaecptr) REGPARAM;
static void akiko_lput (uaecptr, uae_u32) REGPARAM;
static void akiko_wput (uaecptr, uae_u32) REGPARAM;
static void akiko_bput (uaecptr, uae_u32) REGPARAM;

static uae_u32 akiko_bget2 (uaecptr addr, int msg)
{
	uae_u8 v = 0;

	addr &= 0x3f;

	switch (addr)
	{
		/* "C0CACAFE" = Akiko identification.
		 * Kickstart Akiko C2P support requires $CAFE at $B80002.W
		 * $B80000 $C0CA is not checked.
		 */
	case 0x00:
		return 0xC0;
	case 0x01:
	case 0x02:
		return 0xCA;
	case 0x03:
		return 0xFE;
		/* NVRAM */
	case 0x30:
	case 0x31:
	case 0x32:
	case 0x33:
				v =  akiko_nvram_read (addr - 0x30);
		return v;
		/* C2P */
	case 0x38:
	case 0x39:
	case 0x3a:
	case 0x3b:
				v = akiko_c2p_read (addr - 0x38);
		return v;
	}

	
	switch (addr)
	{
		/* CDROM control */
		case 0x04:
		case 0x05:
		case 0x06:
		case 0x07:
			v = akiko_get_long (cdrom_intreq, addr - 0x04);
			break;
		case 0x08:
		case 0x09:
		case 0x0a:
		case 0x0b:
			v = akiko_get_long(cdrom_intena, addr - 0x08);
			break;
		case 0x0c:
		case 0x0d:
		case 0x0e:
		case 0x0f:
			// read only duplicate of intena
			v = akiko_get_long(cdrom_intena, addr - 0x0c);
			break;

		// 0x18-0x1b are mirrored to 0x10, 0x14 and 0x1c
		case 0x18:

		case 0x10:
		case 0x14:
		case 0x1c:
			v = cdrom_subcodeoffset;
			break;
		case 0x19:

		case 0x11:
		case 0x15:
		case 0x1d:
			v = cdcomtxinx;
			break;
		case 0x1a:

		case 0x12:
		case 0x16:
		case 0x1e:
			v = cdcomrxinx;
			break;
		case 0x1b:

		case 0x13:
		case 0x17:
		case 0x1f:
			v = 0;
			break;

		case 0x20:
		case 0x21:
			v = akiko_get_long (cdrom_pbx, addr - 0x20 + 2);
			break;
		case 0x24:
		case 0x25:
		case 0x26:
		case 0x27:
			v = akiko_get_long (cdrom_flags, addr - 0x24);
			break;

		case 0x28:
			if (!(cdrom_flags & CDFLAG_RXD) && cdrom_receive_offset < cdrom_receive_length) {
				cdrom_last_rx = cdrom_result_buffer[cdrom_receive_offset++];
				if (cdrom_receive_offset == cdrom_receive_length) {
					cdrom_intreq &= ~CDINTERRUPT_DRIVERECV;
					cdrom_receive_length = 0;
					set_status(CDINTERRUPT_DRIVEXMIT);
				}
			} else {
				cdrom_intreq &= ~CDINTERRUPT_DRIVERECV;
			}
			v = cdrom_last_rx;
			break;

		default:
			write_log ("akiko_bget: unknown address %08X PC=%08X\n", addr, m68k_getpc (&regs));
			v = 0;
			break;
	}
	akiko_internal ();
	return v;
}

static void check_read_c2p(uaecptr addr)
{
	if (addr < 0x38 || addr >= 0x3c)
		return;
	akiko_read_offset++;
	akiko_read_offset &= 7;
}

static uae_u32 REGPARAM2 akiko_bget (uaecptr addr)
{
	uae_u8 v;
	addr &= 0xffff;
	if (addr >= 0x8000)
		return 0;
	v = akiko_bget2 (addr, 1);
	check_read_c2p(addr);
	return v;
}

static uae_u32 REGPARAM2 akiko_wget (uaecptr addr)
{
	uae_u16 v;
	addr &= 0xffff;
	if (addr >= 0x8000)
		return 0;
	v = akiko_bget2 (addr + 1, 0);
	v |= akiko_bget2 (addr + 0, 0) << 8;
	check_read_c2p(addr);
	return v;
}

static uae_u32 REGPARAM2 akiko_lget (uaecptr addr)
{
	uae_u32 v;

	addr &= 0xffff;
	if (addr >= 0x8000)
		return 0;
	v = akiko_bget2 (addr + 3, 0);
	v |= akiko_bget2 (addr + 2, 0) << 8;
	v |= akiko_bget2 (addr + 1, 0) << 16;
	v |= akiko_bget2 (addr + 0, 0) << 24;
	check_read_c2p(addr);
	return v;
}

static void akiko_bput2 (uaecptr addr, uae_u32 v, int msg)
{
	uae_u32 tmp;

	addr &= 0x3f;
	v &= 0xff;


	switch (addr)
	{
	case 0x30:
	case 0x31:
	case 0x32:
	case 0x33:
				akiko_nvram_write (addr - 0x30, v);
		return;

	case 0x38:
	case 0x39:
	case 0x3a:
	case 0x3b:
				akiko_c2p_write (addr - 0x38, v);
		return;
	}

	
	switch (addr)
	{
	case 0x08:
	case 0x09:
	case 0x0a:
	case 0x0b:
		akiko_put_long (&cdrom_intena, addr - 0x08, v);
		cdrom_intena &= 0xff000000;
		break;
	case 0x10:
	case 0x11:
	case 0x12:
	case 0x13:
		akiko_put_long (&cdrom_addressdata, addr - 0x10, v);
		cdrom_addressdata &= 0x00fff000;
		break;
	case 0x14:
	case 0x15:
	case 0x16:
	case 0x17:
		akiko_put_long (&cdrom_addressmisc, addr - 0x14, v);
		cdrom_addressmisc &= 0x00fffc00;
		subcode_address = cdrom_addressmisc | 0x100;
		cdrx_address = cdrom_addressmisc;
		cdtx_address = cdrom_addressmisc | 0x200;
		break;
	case 0x18:
		cdrom_intreq &= ~CDINTERRUPT_SUBCODE;
		break;
	case 0x1d:
		cdrom_intreq &= ~CDINTERRUPT_TXDMADONE;
		cdcomtxcmp = v;
		cdrom_tx_dma_delay = 3;
		break;
	case 0x1f:
		cdrom_intreq &= ~CDINTERRUPT_RXDMADONE;
		cdcomrxcmp = v;
		cdrom_rx_dma_delay = 3;
		break;
	case 0x20:
	case 0x21:
		tmp = cdrom_pbx;
		akiko_put_long (&cdrom_pbx, addr - 0x20 + 2, v);
		cdrom_pbx |= tmp;
		cdrom_pbx &= 0xffff;
		// cdrom_pbx stays zeroed if disabled.
		if (!(cdrom_flags & CDFLAG_PBX))
			cdrom_pbx = 0x0000;
		cdrom_intreq &= ~CDINTERRUPT_PBX;
		break;
	case 0x24:
	case 0x25:
	case 0x26:
	case 0x27:
		tmp = cdrom_flags;
		akiko_put_long (&cdrom_flags, addr - 0x24, v);
		if ((cdrom_flags & CDFLAG_ENABLE) && !(tmp & CDFLAG_ENABLE)) {
			cdrom_sector_counter = 0;
			cdrom_intreq &= ~CDINTERRUPT_OVERFLOW;
		}
		if (!(cdrom_flags & CDFLAG_PBX)) {
			cdrom_pbx = 0x0000;
		}
		cdrom_flags &= 0xff800000;
		break;
	case 0x28:
		if (!(cdrom_flags & CDFLAG_TXD)) {
			cdrom_intreq &= ~CDINTERRUPT_DRIVEXMIT;
			if (can_send_command()) {
				cdrom_add_command_byte(v);
				if (can_send_command()) {
					set_status(CDINTERRUPT_DRIVEXMIT);
				}
			}
		}
		break;

	default:
		write_log ("akiko_bput: unknown address %08X=%02X PC=%08X\n", addr, v & 0xff, m68k_getpc (&regs));
		break;
	}
	akiko_internal ();
}


static void REGPARAM2 akiko_bput (uaecptr addr, uae_u32 v)
{
	addr &= 0xffff;
	if (addr >= 0x8000)
		return;
	akiko_bput2 (addr, v, 1);
}

static void REGPARAM2 akiko_wput (uaecptr addr, uae_u32 v)
{
	addr &= 0xffff;
	if (addr >= 0x8000)
		return;
	akiko_bput2 (addr + 1, v & 0xff, 0);
	akiko_bput2 (addr + 0, v >> 8, 0);
}

static void REGPARAM2 akiko_lput (uaecptr addr, uae_u32 v)
{
	addr &= 0xffff;
	if (addr >= 0x8000)
		return;
	akiko_bput2 (addr + 3, (v >> 0) & 0xff, 0);
	akiko_bput2 (addr + 2, (v >> 8) & 0xff, 0);
	akiko_bput2 (addr + 1, (v >> 16) & 0xff, 0);
	akiko_bput2 (addr + 0, (v >> 24) & 0xff, 0);
}


addrbank akiko_bank = {
    akiko_lget, akiko_wget, akiko_bget,
    akiko_lput, akiko_wput, akiko_bput,
    default_xlate, default_check, NULL
};

/* A delay loop of the extended ROM is made for the speed of a 68EC020 */
static void patchrom (void)
{
    static const uae_u8 patchdata[] = { 0x0c, 0x82, 0x00, 0x00, 0x03, 0xe8, 0x64, 0x00, 0x00, 0x46 };
    uae_u8 *p = extendedkickmemory;
    int i;

    if (!p || cpu_speed () == 0)
	return;
    for (i = 0; i < 524288 - 512; i++)
	if (!memcmp (p + i, patchdata, sizeof patchdata)) {
	    p[i + 6] = p[i + 8] = 0x4e;
	    p[i + 7] = p[i + 9] = 0x71;
	    write_log ("CD32: extended rom delay loop patched at 0x%08x\n", i + 6 + 0xe00000);
	    return;
	}
}

void akiko_reset (void)
{
    if (!cd32_enabled)
	return;
    patchrom ();
    cdimage_pause (0);
    cdimage_stop ();
    cdimage_volume (100);
    nvram_read ();
    akiko_c2p_precalculate ();

    if (savestate_state != STATE_RESTORE) {
	cdrom_audiostatus = cdrom_audiotimeout = cdrom_paused = cdrom_playing = 0;
	cdrom_receive_length = cdrom_receive_offset = 0;
	cdrom_speed = 1;
	cdrom_current_sector = -1;
	cdrom_data_offset = -1;
	cdcomtxinx = 0;
	cdcomrxinx = 0;
	cdcomtxcmp = 0;
	cdcomrxcmp = 0;
	cdrom_pbx = 0;
	lastmediastate = -1;
	cdrom_disk = 0;
	cdrom_last_rx = 0;
	cdrom_intreq = CDINTERRUPT_SUBCODE;
	cdrom_subcodeoffset = 0xc2;
	cdrom_intena = 0;
	cdrom_flags = 0;
	cdrom_toc_counter = -1;
	cdrom_command_active = 0;
	cdrom_command_length = 0;
	mediachanged = 0;
	mediacheckcounter = 0;
	cd_initialized = 0;
    }
    cdrom_led = 0;
}

void akiko_free (void)
{
    if (nvram_dirty)
	nvram_save ();
    cdimage_stop ();
}

/* CIA A, LED/OVL: the overlay pin mutes the CD */
void akiko_mute (int muted)
{
    static int old;

    if (cd32_enabled && muted != old) {
	old = muted;
	cdimage_volume (muted ? 0 : 100);
    }
}

#ifdef SAVESTATE

uae_u8 *save_akiko (uae_u32 *len, uae_u8 *dstptr)
{
	uae_u8 *dstbak, *dst;
	int i;

	if (!cd32_enabled) {
		return NULL;
	}

	if (dstptr)
		dstbak = dst = dstptr;
	else
		dstbak = dst = malloc (1000);
	save_u16 (0);
	save_u16 (0xCAFE);
	save_u32 (cdrom_intreq);
	save_u32 (cdrom_intena);
	save_u32 (0);
	save_u32 (cdrom_addressdata);
	save_u32 (cdrom_addressmisc);
	save_u8 (cdrom_subcodeoffset);
	save_u8 (cdcomtxinx);
	save_u8 (cdcomrxinx);
	save_u8 (0);
	save_u8 (0);
	save_u8 (cdcomtxcmp);
	save_u8 (0);
	save_u8 (cdcomrxcmp);
	save_u16 ((uae_u16)cdrom_pbx);
	save_u16 (0);
	save_u32 (cdrom_flags);
	save_u32 (0);
	save_u32 (0);
	save_u32 (cd32_i2c_direction << 8);
	save_u32 (0);
	save_u32 (0);

	for (i = 0; i < 8; i++)
		save_u32 (akiko_buffer[i]);
	save_u8 ((uae_u8)akiko_read_offset);
	save_u8 ((uae_u8)akiko_write_offset);

	save_u32 ((cdrom_playing ? 1 : 0) | (cdrom_paused ? 2 : 0) | (cdrom_disk ? 4 : 0) | (cdrom_playing > 1 ? 8 : 0));
	if (cdrom_playing)
		cd_qcode (0);
	save_u32 (lsn2msf (last_play_pos));
	save_u32 (lsn2msf (last_play_end));
	save_u8 ((uae_u8)cdrom_toc_counter);

	save_u8 (cdrom_speed);
	save_u8 (cdrom_current_sector);

	save_u32 (0);
	save_u8 (toc_points ());
	save_u32 (toc.start[toc.tracks]);
	/* only here, not in WinUAE */
	save_u32 (cdrom_data_offset);
	save_u32 (cdrom_sector_counter);
	save_u32 (cdrom_seek_delay);
	save_u32 (cdrom_audiotimeout);
	save_u8 (cdrom_command);
	save_u8 (cdrom_command_active);
	save_u8 (cdrom_command_length);
	save_u8 (cdrom_checksum_error);
	save_u8 (cdrom_unknown_command);
	save_u8 (cdrom_receive_length);
	save_u8 (cdrom_receive_offset);
	save_u8 (cdrom_last_rx);
	for (i = 0; i < 32; i++)
		save_u8 (cdrom_result_buffer[i]);
	for (i = 0; i < 32; i++)
		save_u8 (cdrom_command_buffer[i]);

	*len = dst - dstbak;
	return dstbak;
}

const uae_u8 *restore_akiko (const uae_u8 *src, uae_u32 len)
{
	uae_u32 v;
	const uae_u8 *start = src;
	int i;

	restore_u16 ();
	restore_u16 ();
	cdrom_intreq = restore_u32 ();
	cdrom_intena = restore_u32 ();
	restore_u32 ();
	cdrom_addressdata = restore_u32 ();
	cdrom_addressmisc = restore_u32 ();
	subcode_address = cdrom_addressmisc | 0x100;
	cdrx_address = cdrom_addressmisc;
	cdtx_address = cdrom_addressmisc | 0x200;
	cdrom_subcodeoffset = restore_u8 ();
	cdcomtxinx = restore_u8 ();
	cdcomrxinx = restore_u8 ();
	restore_u8 ();
	restore_u8 ();
	cdcomtxcmp = restore_u8 ();
	restore_u8 ();
	cdcomrxcmp = restore_u8 ();
	cdrom_pbx = restore_u16 ();
	restore_u16 ();
	cdrom_flags = restore_u32 ();
	restore_u32 ();
	restore_u32 ();
	v = restore_u32 ();
	cd32_i2c_direction = v >> 8;
	restore_u32 ();
	restore_u32 ();

	for (i = 0; i < 8; i++)
		akiko_buffer[i] = restore_u32 ();
	akiko_read_offset = restore_u8 ();
	akiko_write_offset = restore_u8 ();

	cdrom_playing = cdrom_paused = cdrom_disk = 0;
	v = restore_u32 ();
	if (v & 1)
		cdrom_playing = v & 8 ? 2 : 1;
	if (v & 2)
		cdrom_paused = 1;
	if (v & 4)
		cdrom_disk = 1;
	lastmediastate = cdrom_disk ? 2 : 0;

	last_play_pos = msf2lsn (restore_u32 ());
	last_play_end = msf2lsn (restore_u32 ());
	cdrom_toc_counter = (uae_s8)restore_u8 ();
	cdrom_speed = restore_u8 ();
	cdrom_current_sector = (uae_s8)restore_u8 ();

	restore_u32 ();
	restore_u8 ();
	restore_u32 ();
	cdrom_data_offset = -1;
	cdrom_sector_counter = 0;
	cdrom_seek_delay = cdrom_audiotimeout = 0;
	cdrom_command_active = cdrom_command_length = 0;
	cdrom_receive_length = cdrom_receive_offset = 0;
	if (src + 88 <= start + len) {
		cdrom_data_offset = restore_u32 ();
		cdrom_sector_counter = restore_u32 ();
		cdrom_current_sector = cdrom_data_offset + cdrom_sector_counter;
		cdrom_seek_delay = restore_u32 ();
		cdrom_audiotimeout = restore_u32 ();
		cdrom_command = restore_u8 ();
		cdrom_command_active = restore_u8 ();
		cdrom_command_length = restore_u8 ();
		cdrom_checksum_error = restore_u8 ();
		cdrom_unknown_command = restore_u8 ();
		cdrom_receive_length = restore_u8 () & 31;
		cdrom_receive_offset = restore_u8 () & 31;
		cdrom_last_rx = restore_u8 ();
		for (i = 0; i < 32; i++)
			cdrom_result_buffer[i] = restore_u8 ();
		for (i = 0; i < 32; i++)
			cdrom_command_buffer[i] = restore_u8 ();
	}

	return src;
}


void restore_akiko_finish (void)
{
    if (!cd32_enabled)
	return;
    {
	int counter = cdrom_toc_counter;

	get_cdrom_toc ();
	cdrom_toc_counter = counter;
    }
    disc_id = cdimage_id ();
    if (toc.tracks && lastmediastate)
	lastmediastate = cdrom_disk = 1;
    akiko_c2p_do ();
    cd_initialized = 2;
#ifdef AKIKO_TRACE
    write_log ("CD32 restored: playing %d paused %d pos %d end %d intreq %08x intena %08x flags %08x rx %02x/%02x tx %02x/%02x disk %d\n", cdrom_playing, cdrom_paused, last_play_pos, last_play_end,
	cdrom_intreq, cdrom_intena, cdrom_flags, cdcomrxinx, cdcomrxcmp, cdcomtxinx, cdcomtxcmp, cdrom_disk);
#endif
    if (cdrom_playing) {
	int paused = cdrom_paused, playing = cdrom_playing, timeout = cdrom_audiotimeout;

	if (cd_play_audio (last_play_pos, last_play_end, 0))
	    cdimage_pause (paused);
	cdrom_paused = paused;
	cdrom_playing = playing;
	cdrom_audiotimeout = timeout;
	cdrom_audiostatus = cdimage_status ();
    }
}

#endif /* SAVESTATE */
