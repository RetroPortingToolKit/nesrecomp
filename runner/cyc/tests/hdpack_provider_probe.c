/* What a title's artwork provider can say about the background: tiles that
 * follow layers off the game's scroll, one room pushed down by an inventory,
 * and mirrored art. Literal expectations; no ROM, pack or image file. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#define NESRECOMP_CYCLE_HDPACK 1
#define NESRECOMP_CYCLE_HDPACK_MODS 1
#include "../cyc_hdpack.c"

HwMachine hw;
HwCart hw_cart;
HwPpu ppu;
CycLine hw_frame_lines[240];
uint32_t hw_palette_argb[512];
HwRegionTiming hw_region_timing;
int hdpack_loaded=1;
static HdPixel pixels[256*240];
static HdSprite sprites[256*240*HD_PIXEL_SPRITES];
static HdJobOffset scroll[240];
static HdRoomChange told;
static int told_active;
static uint8_t chr[0x2000],name_table[0x1000];
HdPixel *hdpack_pixels(void) { return pixels; }
HdSprite *hdpack_sprites(void) { return sprites; }
HdJobOffset *hdpack_line_scroll(void) { return scroll; }
void hdpack_invalidate_conditions(void) {}
void hdpack_room_change(const HdRoomChange *c) { told_active=c!=NULL;if(c)told=*c; }
uint8_t cyc_render_chr(uint16_t a) { return chr[a&0x1fff]; }
uint8_t cyc_render_nametable(uint16_t a) { return name_table[a&0xfff]; }

/* Only the frame preparation runs here. */
#define UNUSED(type,name,args) type name args { abort(); }
UNUSED(int,hdpack_active,(void)) UNUSED(int,hdpack_scale,(void)) UNUSED(int,hdpack_unlimited_sprites,(void))
UNUSED(int,hdpack_load,(const char *a,int b,int c)) UNUSED(void,hdpack_unload,(void))
UNUSED(void,hdpack_map_tile_positions,(void (*a)(int *,int *)))
UNUSED(void,hdpack_condition_memory,(int (*a)(uint16_t,uint8_t *)))
UNUSED(void,hdpack_upscale,(const uint32_t *a,int b,uint32_t *c))
UNUSED(const HdJobFrame *,hdpack_prepare_jobs_with_native_area,(const uint32_t *a,int b,HdNativeArea c))
UNUSED(void,hdpack_jobs_release,(const HdJobFrame *a))
UNUSED(int,hdpack_render_jobs,(const HdJobFrame *a,unsigned b,uint32_t *c,size_t d))
UNUSED(void,hdpack_audio_connect,(void)) UNUSED(size_t,hdpack_audio_state_size,(void))
UNUSED(int,hdpack_audio_state_save,(uint8_t *a,size_t b)) UNUSED(int,hdpack_audio_state_load,(const uint8_t *a,size_t b))
UNUSED(int,hdpack_audio_state_validate,(const uint8_t *a,size_t b))
UNUSED(uint64_t,cyc_render_generation,(void)) UNUSED(const uint32_t *,cyc_frame_argb,(void))
UNUSED(void,nes_mod_lock_hd_pack,(void)) UNUSED(uint32_t,hw_cart_mmc5_chr_index,(uint16_t a))
UNUSED(bool,cyc_mod_apply_cart_payload_guarded,(const uint8_t *a,const uint8_t *b,size_t c))
int nes_mod_register_activation_plugin(const char *id,NESModActivationCallback f) { (void)id;(void)f;return 1; }
int nes_mod_register_savestate_hook(const char *id,NESModSavestateGet g,NESModSavestateSet s) { (void)id;(void)g;(void)s;return 1; }
int nes_mod_register_savestate_validator(const char *id,NESModSavestateValidate v) { (void)id;(void)v;return 1; }

static NESModHdRoomChange plan;
static int planned;
static int room_plan(NESModHdRoomChange *c) { if(planned)*c=plan;return planned; }
static uint8_t one_room(unsigned x,unsigned y) { (void)x;(void)y;return 7; }
/* The tile a place holds: its number is its row, 0x40 on from the next screen. */
static int coming(unsigned x,unsigned y,uint8_t *tile,uint8_t *palette) {
    (void)x;*tile=(uint8_t)(0x80|y/8);*palette=2;return 1;
}
static const uint8_t plain[16]={1,2,3},turned[16]={0x80,0x40,0xc0};
static const uint8_t *mirror(const uint8_t pattern[16]) { return memcmp(pattern,plain,16)?NULL:turned; }
static const NESModHdArtworkProvider provider={.id="test",.room_change=room_plan,.mirrored_art=mirror};
static const NESModHdPack pack={.artwork_provider=&provider};
const NESModHdPack *nes_mod_hd_pack(void) { return &pack; }

/* A picture whose line y shows name-table row top+y; the register held row t. */
static void picture(int top,int t) {
    memset(&pipeline,0,sizeof pipeline);memset(recorded,0,sizeof recorded);
    for(int y=0;y<240;y++) {
        unsigned row=(unsigned)(y<64?y:top+y-64)%480,in=row%240,held_row=(unsigned)t%240;
        hw_frame_lines[y].v=(uint16_t)((in&7)<<12|(row>=240?0x800:0)|in/8<<5);
        pipeline.line_scroll[y].t=y<64?0:(uint16_t)((held_row&7)<<12|(t>=240?0x800:0)|held_row/8<<5);
        for(int x=0;x<256;x++) {
            HdRecordedPixel *p=&recorded[y*256+x];
            p->bg_valid=1;p->bg_index=-1;p->bg_x=x&7;p->bg_y=row&7;p->bg_tile[0]=(uint8_t)(row/8);p->bg_tile[15]=0x55;
        }
    }
}
/* The name-table row a prepared pixel shows, by the marks above; coming tiles
 * have their number in every pattern byte. */
static int row_at(int y) {
    const HdPixel *p=&pixels[y*256+100];
    if(!p->bg_has)return -1;
    return (p->bg_t16[15]==0x55?p->bg_t16[0]:1000+(p->bg_t16[0]&0x7f))*8+p->bg_oy;
}
static int failures;
#define CHECK(value,name) do{if(!(value)){fprintf(stderr,"FAIL: %s\n",name);++failures;}}while(0)
int main(void) {
    hw_cart.chr_ram=true;
    for(int i=0;i<0x2000;i++)chr[i]=(uint8_t)(i>>4);
    for(int i=0;i<32;i++)ppu.palette[i]=(uint8_t)i;

    /* The game's rows are three on from where the pack's layers stand. */
    plan=(NESModHdRoomChange){.first_row=64,.room=one_room,.coming_tile=coming,.layers=NES_MOD_HD_LAYERS_SCROLL};
    planned=1;picture(103,100);prepare_pixels();
    CHECK(row_at(67)==103 && row_at(239)==103+172,"tiles stand with layers placed by the scroll register");
    CHECK(row_at(63)==63,"the status bar does not follow");
    CHECK(row_at(64)==8000+100 && row_at(66)==8000+102,"the lines this opens show the rows before");
    CHECK(pixels[64*256].bg_p0==0 && pixels[64*256].bg_p1==9 && pixels[64*256].bg_p3==11,"in their own colors");
    CHECK(told_active && told.first_row==64 && told.room(0,70)==7 && !told.moved_down,"rules see the rooms");
    HdPixel seen;
    CHECK(told.outside(100,67,100,59,&seen) && seen.bg_t16[0]==(0x80|(103-8)/8),
          "a neighbour out of view counts from the followed place");

    /* The other way: the layers already rest, the picture has three lines to go. */
    plan.layers=NES_MOD_HD_LAYERS_ROW;plan.layers_row=240;picture(237,237);prepare_pixels();
    CHECK(row_at(64)==240 && row_at(236)==412,"tiles move up to a resting layer");
    CHECK(row_at(237)==8000+413 && row_at(239)==8000+415,"and open lines at the bottom");
    /* Rows a game no longer has are shown as it last displayed them. */
    plan.coming_tile=NULL;planned=0;prepare_pixels();
    CHECK(!told_active && row_at(64)==237,"without a room change nothing moves");
    planned=1;plan.layers=NES_MOD_HD_LAYERS_WITH_PICTURE;picture(200,200);prepare_pixels();
    CHECK(row_at(64)==200,"layers that move with the picture move nothing");
    plan.layers=NES_MOD_HD_LAYERS_SCROLL;picture(211,206);prepare_pixels();
    CHECK(row_at(64)==206 && row_at(68)==210 && row_at(69)==211,"opened lines remember what was shown there");
    plan.layers=NES_MOD_HD_LAYERS_ROW;plan.layers_row=64;prepare_pixels();
    CHECK(row_at(64)==211,"a distance no scroll has is ignored");

    /* An inventory: line 239 shows row 189, and the rest is in the name table. */
    plan=(NESModHdRoomChange){.first_row=114,.moved_down=50,.rest_row=64};
    picture(14,14);prepare_pixels();
    CHECK(row_at(64)==14 && told.moved_down==50 && told.rest_row==64 && !told.room,"a room moved down keeps its picture");
    memset(name_table,0,sizeof name_table);name_table[25*32+12]=0x33;name_table[0x3c0+6*8+3]=0x04|0x01;
    CHECK(told.outside(100,239,100,239+13,&seen) && seen.bg_t16[5]==0x33 && seen.bg_p1==5,
          "what left the screen is read from the name table");

    planned=0;picture(64,0);
    memcpy(recorded[10].bg_tile,plain,16);prepare_pixels();
    CHECK(pixels[10].bg_hm && !memcmp(pixels[10].bg_t16,turned,16) && !pixels[11].bg_hm,"mirrored art of another tile");
    if(failures)return 1;
    puts("PASS: artwork provider hooks place, remember and mirror background tiles");
    return 0;
}
