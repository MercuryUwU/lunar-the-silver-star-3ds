// Sega CD runtime: Mega Drive side (main 68000, Z80, VDP, YM2612, PSG) and CD side (sub 68000, gate array,
// word RAM, rotation chip, PCM chip, CD drive). The Sega CD BIOS is replaced by C code (bios.c), so no BIOS file is needed.
#pragma once
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

#define M68K_PER_LINE   488
#define SUB_PER_LINE    796      // 12.5 MHz
#define Z80_PER_LINE    228
#define LINES_PER_FRAME 262
#define M68K_PER_FRAME  (M68K_PER_LINE * LINES_PER_FRAME)
#define YM_RATE         53267
#define PCM_RATE        32552
#define SUB_PER_SECTOR  166667   // 75 sectors a second

static inline uint32_t rd16(const uint8_t *p) { return __builtin_bswap16(*(const uint16_t *)p); }
static inline void wr16(uint8_t *p, uint32_t v) { *(uint16_t *)p = __builtin_bswap16((uint16_t)v); }
static inline uint32_t rd32(const uint8_t *p) { return rd16(p) << 16 | rd16(p + 2); }
static inline void wr32(uint8_t *p, uint32_t v) { wr16(p, v >> 16); wr16(p + 2, v & 0xFFFF); }

// ------------------------------------------------------------------ VDP
typedef struct {
    uint8_t  reg[32];
    uint8_t  vram[0x10000];
    uint16_t cram[64];
    uint16_t vsram[40];
    uint16_t addr;
    uint8_t  code, pending, fill_pending;
    uint8_t  vint_pending, hint_pending;
    uint8_t  sprite_ovf, sprite_col, odd;
    int16_t  hint_counter;
    uint16_t line;
    uint16_t read_buf;
    uint8_t  hv_latched;
    uint16_t hv_latch;
    int32_t  dma_cycles;
} VdpState;
extern VdpState V;
#define FB_W 512
extern uint16_t (*g_fb)[FB_W];           // 224 lines; the picture is in the first 320 pixels, centred when 256 wide
extern int g_fb_width, g_skip_render;
void vdp_reset(void);
void vdp_write_data(uint16_t v);
void vdp_write_ctrl(uint16_t v);
uint16_t vdp_read_data(void);
uint16_t vdp_read_status(void);
uint16_t vdp_read_hv(void);
void vdp_render_line(int line);
extern int g_vdp_check, g_vdp_bad;       // PC build: compare the fast and the plain renderer
void vdp_cram_refresh(void);
void vdp_irq_update(void);

// ------------------------------------------------------------------ sound
typedef struct { uint16_t tone[3]; uint8_t vol[4]; uint8_t noise, latch; uint16_t cnt[4]; uint8_t out[4]; uint16_t lfsr; uint32_t frac; } PsgState;
void psg_reset(void);
void psg_write(uint8_t v);
void ym_init(void);
void ym_reset(void);
void ym_write(int port, uint8_t v);
uint8_t ym_read_status(void);
size_t ym_state_size(void);
void ym_state_save(uint8_t *buf);
int ym_state_load(const uint8_t *buf, size_t n);
void audio_sync(void);
int  audio_take(int16_t *out, int max);  // FM + PSG, stereo pairs at YM_RATE
void audio_frame_end(void);
void audio_flush(int frames);            // after 1..8 machine frames: one frame of sound, at the right pitch
extern int g_audio_enabled;
void audio_worker_run(void);
void audio_kick(void);                   // given by the platform
int  audio_busy(void);
int  audio_queued(void);

// ------------------------------------------------------------------ Mega Drive side
typedef struct {
    uint8_t  ram[0x10000];
    uint8_t  zram[0x2000];
    uint32_t zbank;
    uint8_t  z80_busreq, z80_reset;
    uint8_t  pad_th[2], pad_ctrl[2];
    uint8_t  pad[2];          // active-high: U D L R B C A S
    uint32_t frame;
    int32_t  main_left, sub_left;   // cycles still to run (negative = ran too far)
    uint32_t main_clk, sub_clk;     // cycles run since power on
    uint32_t frame_clk;             // main_clk at the start of this frame
    uint32_t zfrac;
} MdState;
extern MdState S;
#define PAD_UP 0x01
#define PAD_DOWN 0x02
#define PAD_LEFT 0x04
#define PAD_RIGHT 0x08
#define PAD_B 0x10
#define PAD_C 0x20
#define PAD_A 0x40
#define PAD_START 0x80

unsigned main_peek(unsigned a);           // a byte as the main CPU sees it, without side effects (0 for hardware registers)
void main_read(void *to, unsigned a, unsigned n);
uint32_t md_now_68k(void);               // main CPU cycles since the start of the frame
int32_t  md_line_cyc(void);
unsigned int md_read8(unsigned int a);   // main CPU bus, everything that is not plain memory
unsigned int md_read16(unsigned int a);
void md_write8(unsigned int a, unsigned int v);
void md_write16(unsigned int a, unsigned int v);
void z80g_init(void);
void z80g_reset(void);
void z80g_run(int cycles);
void z80g_irq(int on);
void z80g_wake(void);                    // something outside changed what the Z80 may be waiting for
int32_t ym_next_event(void);             // Z80 cycle of this frame at which a timer of the FM chip runs out
uint32_t z80g_now(void);

// ------------------------------------------------------------------ CD side
#define CDQ 5
typedef struct {
    int32_t ls_addr;
} PcmPad;
typedef struct {
    uint32_t addr[8], st[8];       // 16.11 fixed point
    uint16_t fd[8], ls[8];
    uint8_t  env[8], pan[8];
    uint8_t  on, enabled, index, bank;
    uint32_t clk;                  // sub clock of the next sample
    uint8_t  ram[0x10000];
} PcmState;
enum { CD_STOP, CD_READ, CD_PLAY, CD_PAUSE_ROM, CD_PAUSE_MSC, CD_SEEK_ROM, CD_SEEK_MSC };
typedef struct {
    int32_t state, seek_wait;      // seek_wait: 1/75 s ticks until the drive arrives
    int32_t lba, end;              // next sector; end = first sector not to read (0 = no limit)
    int32_t track, loop, start;    // audio
    int32_t next_state;
    int32_t cdc_on;
    int32_t q[CDQ], qn;            // sectors in the CDC buffer
    int32_t cur;                   // sector being transferred, -1 = none
    int32_t pos;                   // host transfer position in bytes
    uint8_t buf[4 + 2048];         // header + data of the sector being transferred
    int32_t vol, vol_target, vol_step, master;
    uint32_t play_seq;             // changes when the audio position jumps (tells the platform to restart its stream)
    int32_t play_lba;              // where the platform starts
} CdState;
typedef struct {
    uint8_t  prg[0x80000];
    uint8_t  word[0x40000];        // 2M layout
    uint8_t  bank[2][0x20000];     // 1M layout
    uint8_t  g[0x80];              // gate array registers, sub CPU numbering
    uint8_t  ifl2, sres, sbrq;     // main CPU control of the sub CPU
    uint8_t  irq_pend;             // bit n = level n
    uint8_t  dmna;                 // main CPU asked for word RAM to go to the sub CPU
    uint16_t hint_vec;
    int32_t  gfx_left;             // sub cycles until the rotation chip is done, 0 = idle
    int32_t  timer_left;
    int32_t  sector_left;
    uint32_t stopwatch;
    PcmState pcm;
    CdState  cd;
} ScdState;
extern ScdState C;
extern uint32_t g_gate_ver;        // changes whenever something a waiting CPU could be looking at changes
typedef struct { uint32_t pc, addr, val, clk, ver; int n, idle; } Poll;
extern Poll Pmain, Psub;
void poll_check(Poll *p, uint32_t pc, uint32_t addr, uint32_t val, uint32_t clk, void (*brk)(void));

void scd_reset(void);
void scd_map_word(void);
void scd_map_prg(void);
unsigned gate_main_r8(unsigned r);
void gate_main_w8(unsigned r, unsigned v);
void scd_line_end(void);           // once per scan line: timer, CD, rotation chip
void sub_irq_update(void);
void sub_irq_raise(int level);
void gfx_start(void);
void pcm_run_to(uint32_t clk);
void pcm_reset(void);
unsigned pcm_read(unsigned r);
void pcm_write(unsigned r, unsigned v);
int  pcm_take(int16_t *out, int max);    // stereo pairs at PCM_RATE

// disc (disc.c)
typedef struct { int32_t start, len; int audio; char *file; uint32_t offset; } DiscTrack;   // start = LBA of index 01
extern DiscTrack g_track[100];
extern int g_ntracks, g_leadout;
extern int g_disc_errors;
int  disc_open(const char *cue);           // 0 = ok
extern void (*disc_wake)(void);            // set by the platform: starts disc_ahead_run() on another thread
void disc_ahead(int lba);
void disc_ahead_run(void);
extern int g_disc_sync;                    // sectors that were not there in time and had to be read at once
int  disc_read(int lba, uint8_t *buf2048); // user data of a data sector
int  disc_read_audio(int lba, int n, uint8_t *buf);  // n * 2352 bytes; zero outside the audio tracks
void disc_close(void);
int  disc_track_at(int lba);

// CD drive and BIOS (cd.c, bios.c)
void cd_reset(void);
void cd_tick(void);                // 75 times a second
void cd_frame(void);               // fader, 60 times a second
unsigned cd_host_read(void);       // next word of the sector being transferred
int  cd_dma_ready(void);
void bios_boot(void);
#define BRAM_SIZE 0x2000
typedef struct { char name[11]; uint8_t mode; uint16_t blocks, start; } BramFile;
typedef struct { uint32_t magic; int32_t n; BramFile f[60]; uint8_t data[BRAM_SIZE]; } Bram;
extern Bram g_bram;
extern int g_bram_dirty;
extern int g_cd_speed;             // data sectors per 1/75 s
extern int g_log;                  // host: log BIOS calls

// ------------------------------------------------------------------ CPUs (cpu.c, compiled twice)
void main_cpu_init(void);
void main_cpu_reset(void);
int  main_cpu_run(int cycles);     // returns the cycles used
void main_cpu_irq(int level);
void main_cpu_break(void);
uint32_t main_cpu_clk(void);
uint32_t main_cpu_pc(void);
uint32_t main_cpu_sp(void);
size_t main_cpu_state_size(void);
void main_cpu_state_save(uint8_t *b);
void main_cpu_state_load(const uint8_t *b);
void sub_cpu_init(void);
void sub_cpu_reset(void);
int  sub_cpu_run(int cycles);
void sub_cpu_irq(int level);
void sub_cpu_break(void);
uint32_t sub_cpu_clk(void);
uint32_t sub_cpu_pc(void);
size_t sub_cpu_state_size(void);
void sub_cpu_state_save(uint8_t *b);
void sub_cpu_state_load(const uint8_t *b);
extern int g_force_interp;
extern void (*g_main_hook)(uint32_t pc);   // host: called for each interpreted instruction
extern void (*g_sub_hook)(uint32_t pc);

// ------------------------------------------------------------------ whole machine
void md_init(void);
void md_reset(void);
void md_run_frame(void);
void cpus_talk(void);                    // one CPU changed something the other may wait for
size_t md_state_size(void);
void md_state_save(uint8_t *buf);
int  md_state_load(const uint8_t *buf, size_t len);

#ifdef __cplusplus
}
#endif
