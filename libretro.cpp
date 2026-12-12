/* Changed by Couch Plays (https://github.com/couchplays/supafaust, branch couchplays) on 2026-12-11:
 * the PPU renderer follows the supafaust_renderer option (no longer forced to the multithreaded one), and frames run with video off (RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE) skip drawing (espec.skip).
 * Changed again on 2026-12-12: the multitap on SNES port 2 can be plugged in and out at any time through retro_set_controller_port_device
 * (libretro port 1, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 0)), and is part of the save state (a mark in the state's last 8 bytes).
 * Our changes are distributed under the GNU GPL version 2 or (at your option) any later version, like the rest of this project (COPYING). */
#include <mednafen/mednafen.h>
#include <mednafen/string/string.h>
#include <mednafen/MemoryStream.h>
#include <mednafen/ExtMemStream.h>
#include <mednafen/FileStream.h>
#include <mednafen/MThreading.h>

#include "libretro.h"

using namespace Mednafen;
//
//
//
static struct
{
 retro_environment_t environment;
 retro_video_refresh_t video_refresh;
 retro_audio_sample_t audio_sample;
 retro_audio_sample_batch_t audio_sample_batch;
 retro_input_poll_t input_poll;
 retro_input_state_t input_state;
 //
 retro_log_printf_t log;
} cb;

static int Initialized = 0;
static bool libretro_supports_bitmasks = false;

// MDFN_NOTICE_STATUS, MDFN_NOTICE_WARNING, MDFN_NOTICE_ERROR
void Mednafen::MDFND_OutputNotice(MDFN_NoticeType t, const char* s)
{
 if(cb.log && Initialized)
 {
  retro_log_level rll = RETRO_LOG_DEBUG;

  switch(t)
  {
   case MDFN_NOTICE_STATUS: rll = RETRO_LOG_INFO; break;
   case MDFN_NOTICE_WARNING: rll = RETRO_LOG_WARN; break;
   case MDFN_NOTICE_ERROR: rll = RETRO_LOG_ERROR; break;
  }
  cb.log(rll, "%s", s);
 }
 else
  printf("%s\n", s);
}

// Output from MDFN_printf(); fairly verbose informational messages.
void Mednafen::MDFND_OutputInfo(const char* s)
{
 if(cb.log)
  cb.log(RETRO_LOG_INFO, "%s", s);
 else
  fputs(s, stdout);
}

//
//
//
static MDFNGI *cgi = nullptr;
static std::unique_ptr<int32[]> lw;
static std::unique_ptr<MDFN_Surface> surf;
static uint8* port_data[16] = { 0 };
static size_t ports_active;

static double SoundRate;
static int32 SoundBufMaxSize;
static std::unique_ptr<int16[]> SoundBuf;

static size_t SaveStateSize;

// Couch Plays: the multitaps (SNES port 1, port 2). Port 2's is switched at run time (retro_set_controller_port_device) and
// travels in the state: a state saved with it plugged in ends in CP_MTAP_MARK (the state's last 8 bytes are Mednafen's
// unused slack, zero otherwise), and loading a state plugs it in or out first. A state without the mark is a state without
// the multitap, byte for byte what the unchanged core saves.
static bool cp_mtap[2];
static const uint8 CP_MTAP_MARK[8] = { 'C', 'P', 'm', 't', 1, 0, 0, 0 };
namespace MDFN_IEN_SNES_FAUST
{
 void INPUT_SetMultitap(const bool (&enabled)[2]);
 void INPUT_UpdatePhysicalState(void);
}

// Plugging the tap in adds pads 3-5 (libretro ports 2-4; their bytes join the state's input block) and unplugging it
// removes them, so a state without the tap is laid out exactly as before. The machine after a switch depends only on
// the machine before it: every pad reads as released until the next frame's input, and what is now on port 2 is
// latched and powered afresh (input.cpp INPUT_SetMultitap).
static void cp_set_multitap2(bool on)
{
 if(!cgi || cp_mtap[0] || on == cp_mtap[1])
  return;

 cp_mtap[1] = on;
 if(on)
 {
  MDFN_IEN_SNES_FAUST::INPUT_SetMultitap(cp_mtap);
  for(size_t i = 2; i < 5; i++)
   port_data[i] = MDFNI_SetInput(i, 1/*gamepad*/);
  ports_active = 5;
 }
 else
 {
  for(size_t i = 2; i < 5; i++)
  {
   MDFNI_SetInput(i, 0/*none*/);
   port_data[i] = nullptr;
  }
  ports_active = 2;
  MDFN_IEN_SNES_FAUST::INPUT_SetMultitap(cp_mtap);
 }

 for(size_t i = 0; i < ports_active; i++)
  MDFN_en16lsb<false>(port_data[i], 0);
 MDFN_IEN_SNES_FAUST::INPUT_UpdatePhysicalState();
}

RETRO_API void retro_set_controller_port_device(unsigned port, unsigned device)
{
 // Couch Plays: libretro port 1 (SNES port 2) takes the multitap (RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 0), the id
 // snes9x uses) or, for any other device, a pad. Pads 2-5 are libretro ports 1-4 behind the tap.
 if(port == 1)
  cp_set_multitap2(device == RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 0));
}

RETRO_API void retro_reset(void)
{
 MDFNI_Reset();
}

static void UpdateInput(void)
{
 cb.input_poll();

 for(size_t port = 0; port < ports_active; port++)
 {
   uint16 bs;
   if (libretro_supports_bitmasks)
   {
    bs = cb.input_state(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_MASK);
   }
   else
   {
    bs = 0;
    //
    for(unsigned i = RETRO_DEVICE_ID_JOYPAD_B; i < (RETRO_DEVICE_ID_JOYPAD_R3 + 1); i++)
     bs |= (bool)cb.input_state(port, RETRO_DEVICE_JOYPAD, 0, i) << i;
    //
  }
  MDFN_en16lsb<false>(port_data[port], bs);
 }
}

void Mednafen::MDFND_MidSync(const EmulateSpecStruct* espec, const unsigned flags)
{
 const int16* const sbuf = espec->SoundBuf + espec->SoundBufSizeALMS;
 const int32 scount = espec->SoundBufSize - espec->SoundBufSizeALMS;

 if(scount)
  cb.audio_sample_batch(sbuf, scount);
 //
 if(flags & MIDSYNC_FLAG_UPDATE_INPUT)
  UpdateInput();
}

static INLINE MDFN_PixelFormat RPFtoMPF(const retro_pixel_format rpf)
{
 MDFN_PixelFormat ret;

 if(rpf == RETRO_PIXEL_FORMAT_RGB565)
 {
  ret = MDFN_PixelFormat::RGB16_565;
 }
 else if(rpf == RETRO_PIXEL_FORMAT_0RGB1555)
 {
  ret = MDFN_PixelFormat::IRGB16_1555;
 }
 else if(rpf == RETRO_PIXEL_FORMAT_XRGB8888)
 {
  ret = MDFN_PixelFormat::ARGB32_8888;
 }
 else
 {
  assert(0);
 }

 return ret;
}

static NO_INLINE void DoFrame(MDFN_Surface* s)
{
 UpdateInput();
 //
 EmulateSpecStruct espec;
 int lr_avenable = 0x3;

 if(!cb.environment(RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE, &lr_avenable))
  lr_avenable = 0x3;

 lw[0] = ~0;	// Must be ~0 and not another value.
 espec.surface = s;
 espec.LineWidths = lw.get();
 espec.skip = !(lr_avenable & 0x1);		// Skips drawing the frame if true; espec.surface and espec.LineWidths must still be valid when true, however.

 espec.SoundRate = SoundRate;
 espec.SoundBuf = SoundBuf.get(); // Should have enough room for 100ms of sound to be on the safe side.
 espec.SoundBufMaxSize = SoundBufMaxSize;

 MDFNI_Emulate(&espec);
 //
 //
 //
 if(espec.surface->format.opp == 2)
 {
  cb.video_refresh(espec.surface->pix<uint16>() + espec.DisplayRect.x + espec.DisplayRect.y * espec.surface->pitchinpix,
	(lw[0] == ~0) ? espec.DisplayRect.w : lw[espec.DisplayRect.y],
	espec.DisplayRect.h,
	espec.surface->pitchinpix * sizeof(uint16));
 }
 else
 {
  cb.video_refresh(espec.surface->pix<uint32>() + espec.DisplayRect.x + espec.DisplayRect.y * espec.surface->pitchinpix,
	(lw[0] == ~0) ? espec.DisplayRect.w : lw[espec.DisplayRect.y],
	espec.DisplayRect.h,
	espec.surface->pitchinpix * sizeof(uint32));
 }
}

RETRO_API void retro_run(void)
{
 if(MDFN_UNLIKELY(CheatsChanged))
 {
  MDFNI_DelCheats();
  //
  MemoryPatch mp;

  for(size_t i = 0; i < Cheats.size(); i++)
  {
   for(auto const& cfie : cgi->CheatInfo.CheatFormatInfo)
   {
     if(!cfie.DecodeCheat(Cheats[i], &mp))
     {
      MDFNI_AddCheat(mp);
      //
      mp = MemoryPatch();
     }
     break;
   }
  }

  CheatsChanged = false;
 }
 //
 //
 //
  DoFrame(surf.get());

  bool updated = false;
  if (cb.environment(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &updated) && updated)
  {
      check_variables(true);
  }
}

RETRO_API size_t retro_serialize_size(void)
{
 return SaveStateSize;
}

RETRO_API bool retro_serialize(void* data, size_t size)
{
 ExtMemStream ssms(data, size);
 MDFNSS_SaveSM(&ssms, true);
 if(cp_mtap[1])
 {
  if(size < sizeof(CP_MTAP_MARK) || ssms.tell() > size - sizeof(CP_MTAP_MARK))
   return false;

  memcpy((uint8*)data + size - sizeof(CP_MTAP_MARK), CP_MTAP_MARK, sizeof(CP_MTAP_MARK));
 }
 return true;
}

RETRO_API bool retro_unserialize(const void* data, size_t size)
{
 if(size >= sizeof(CP_MTAP_MARK))
  cp_set_multitap2(!memcmp((const uint8*)data + size - sizeof(CP_MTAP_MARK), CP_MTAP_MARK, sizeof(CP_MTAP_MARK)));

 ExtMemStream ssms(data, size);
 MDFNSS_LoadSM(&ssms, true);
 return true;
}

MDFN_COLD RETRO_API bool retro_load_game(const retro_game_info* game)
{
 assert(game);
 assert(game->data);
 //
  MDFN_PixelFormat nf = MDFN_PixelFormat::ARGB32_8888;

  ports_active = 2;
  //
  options_defaults.clear();
  for(const struct retro_variable* opt = options; opt->key; opt++)
  {
   std::string v;

   for(size_t i = 0; opt->value[i]; i++)
   {
    if(opt->value[i] == ';')
    {
     do { i++; } while(MDFN_isspace(opt->value[i]));
     //
     size_t j;
     for(j = i; opt->value[j] && opt->value[j] != '|'; j++)
     {
      //
     }
     options_defaults[opt->key] = std::string(opt->value + i, j - i);
     break;
    }
   }
  }
  //
  pipe_option("supafaust_correct_aspect", "snes_faust.correct_aspect");
  pipe_option("supafaust_h_filter", "snes_faust.h_filter");
  pipe_option("supafaust_deinterlacer", "video.deinterlacer");
  pipe_option("supafaust_slstart", "snes_faust.slstart");
  pipe_option("supafaust_slend", "snes_faust.slend");
  pipe_option("supafaust_slstartp", "snes_faust.slstartp");
  pipe_option("supafaust_slendp", "snes_faust.slendp");
  pipe_option("supafaust_region", "snes_faust.region");
  pipe_option("supafaust_thread_affinity_ppu", "snes_faust.affinity.ppu");
  pipe_option("supafaust_renderer", "snes_faust.renderer");
  pipe_option_bool("supafaust_frame_begin_vblank", "snes_faust.frame_begin_vblank");
  //
  //
  {
   const char* const v = get_option("supafaust_pixel_format");
   retro_pixel_format rpf;

   if(!MDFN_strazicmp(v, "rgb565"))
    rpf = RETRO_PIXEL_FORMAT_RGB565;
   else if(!MDFN_strazicmp(v, "xrgb8888"))
    rpf = RETRO_PIXEL_FORMAT_XRGB8888;
   else
    rpf = RETRO_PIXEL_FORMAT_0RGB1555;

   nf = RPFtoMPF(rpf);

   cb.environment(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &rpf);
  }
  //
  //
  {
   static const struct
   {
    const char* lrv;
    const char* spex;
    const char* spex_sound;
   } ttab[] =
   {
    { "disabled",	"0", "0" },
    { "video",		"1", "0" },
    { "video+audio",	"1", "1" },
    { NULL }
   };

   const char* const v = get_option("supafaust_run_ahead");

   for(auto const& tte : ttab)
   {
    if(!tte.lrv)
    {
     fprintf(stderr, "Bad value for option supafaust_run_ahead.");
     abort(); 
    }

    if(!MDFN_strazicmp(v, tte.lrv))
    {
     MDFNI_SetSetting("snes_faust.spex", tte.spex);
     MDFNI_SetSetting("snes_faust.spex.sound", tte.spex_sound);
     break;
    }
   }
  }
  //
  //
  {
   struct retro_input_descriptor input_descriptors[] = {
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "B" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y, "Y" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "Select" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "Start" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "D-Pad Up" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "D-Pad Down" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "D-Pad Left" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "D-Pad Right" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "A" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X, "X" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L, "L" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R, "R" },

    { 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "B" },
    { 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y, "Y" },
    { 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "Select" },
    { 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "Start" },
    { 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "D-Pad Up" },
    { 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "D-Pad Down" },
    { 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "D-Pad Left" },
    { 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "D-Pad Right" },
    { 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "A" },
    { 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X, "X" },
    { 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L, "L" },
    { 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R, "R" },

    { 2, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "B" },
    { 2, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y, "Y" },
    { 2, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "Select" },
    { 2, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "Start" },
    { 2, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "D-Pad Up" },
    { 2, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "D-Pad Down" },
    { 2, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "D-Pad Left" },
    { 2, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "D-Pad Right" },
    { 2, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "A" },
    { 2, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X, "X" },
    { 2, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L, "L" },
    { 2, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R, "R" },

    { 3, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "B" },
    { 3, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y, "Y" },
    { 3, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "Select" },
    { 3, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "Start" },
    { 3, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "D-Pad Up" },
    { 3, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "D-Pad Down" },
    { 3, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "D-Pad Left" },
    { 3, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "D-Pad Right" },
    { 3, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "A" },
    { 3, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X, "X" },
    { 3, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L, "L" },
    { 3, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R, "R" },

    {0},
   };
   
   cb.environment(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, input_descriptors);
  }
  //
  //
  {
   static const struct
   {
    const char* lrv;
    const char* sport1;
    const char* sport2;
    size_t ports_active;
   } ttab[] =
   {
    { "disabled",    "0", "0", 2 },
    { "port1",	     "1", "0", 5 },
    { "port2",	     "0", "1", 5 },
    { "port1+port2", "1", "1", 8 }, 

    { NULL }
   };

   const char* const v = get_option("supafaust_multitap");

   for(auto const& tte : ttab)
   {
    if(!tte.lrv)
    {
     fprintf(stderr, "Bad value for option supafaust_multitap.");
     abort(); 
    }

    if(!MDFN_strazicmp(v, tte.lrv))
    {
     MDFNI_SetSetting("snes_faust.input.sport1.multitap", tte.sport1);
     MDFNI_SetSetting("snes_faust.input.sport2.multitap", tte.sport2);
     ports_active = tte.ports_active;
     cp_mtap[0] = tte.sport1[0] == '1';
     cp_mtap[1] = tte.sport2[0] == '1';
     break;
    }
   }
  }

  pipe_option("supafaust_cx4_clock_rate", "snes_faust.cx4.clock_rate");
  pipe_option("supafaust_superfx_clock_rate", "snes_faust.superfx.clock_rate");
  pipe_option_bool("supafaust_superfx_icache", "snes_faust.superfx.icache");

   //
  //
  //
  std::string dir, fbase, ext = ".sfc";
  
  if (game->path)
   NVFS.get_file_path_components(game->path, &dir, &fbase, &ext);

  ExtMemStream gs(game->data, game->size);
  GameFile gf({&NVFS, dir, &gs, MDFN_strazlower(ext.size() ? ext.substr(1) : ext), fbase, { &NVFS, dir, fbase }});
  cgi = MDFNI_LoadGame(&gf);
  //
  //
  for(size_t i = 0; i < ports_active; i++)
  {
   port_data[i] = MDFNI_SetInput(i/*port*/, 1/*device type id, gamepad*/);
  }

  SoundRate = get_option_signed("supafaust_audio_rate");
  if(!SoundRate)
   SoundRate = cgi->IdealSoundRate;
  assert(SoundRate);
  SoundBufMaxSize = ceil((SoundRate + 9) / 10);
  SoundBuf.reset(new int16[SoundBufMaxSize * cgi->soundchan]);
  lw.reset(new int32[cgi->fb_height]);
  memset(lw.get(), 0, sizeof(int32) * cgi->fb_height);
  surf.reset(new MDFN_Surface(nullptr, cgi->fb_width, cgi->fb_height, cgi->fb_width, nf));
  //
  {
   MemoryStream ssms(65536);
   MDFNSS_SaveSM(&ssms, true);

   SaveStateSize = ssms.size(); // FIXME for other than snes_faust, may grow.
   SaveStateSize += 64*2*4*2; // OwlBuffer-related kludge, leftover, 2 channels(l/r), 4 bytes per sample, *2 again for MSU1
  }
  //
  {
   const uint64 affinity = get_option_unsigned("supafaust_thread_affinity_emu");

   if(affinity != 0)
   {
    affinity_save = MThreading::Thread_SetAffinity(nullptr, affinity);
   }
  }
  //
  options_defaults.clear();

 return true;
}

MDFN_COLD RETRO_API bool retro_load_game_special(unsigned game_type, const retro_game_info* info, size_t num_info)
{
 return false;
}

MDFN_COLD RETRO_API void retro_unload_game(void)
{
 Cleanup();
}

RETRO_API unsigned retro_get_region(void)
{
 assert(cgi);
 //
 unsigned ret;

 switch(cgi->VideoSystem)
 {
  default:
  case VIDSYS_NONE:
  case VIDSYS_NTSC:
  case VIDSYS_PAL_M:
	ret = RETRO_REGION_NTSC;
	break;

  case VIDSYS_PAL:
  case VIDSYS_SECAM:
	ret = RETRO_REGION_PAL;
	break;

/*
  case VIDSYS_PAL_M:
  case VIDSYS_SECAM:
	ret = ~0U;
	break;
*/
 }

 return ret;
}

namespace MDFN_IEN_SNES_FAUST
{
 MDFN_COLD uint8* GetNV(uint32* size);
}

RETRO_API void* retro_get_memory_data(unsigned id)
{
 assert(cgi);
 if(/*!cgi->GetNV ||*/ id != RETRO_MEMORY_SAVE_RAM)
  return nullptr;
 //
 uint32 size;

 return MDFN_IEN_SNES_FAUST::GetNV(&size); //cgi->GetNV(&size);
}

RETRO_API size_t retro_get_memory_size(unsigned id)
{
 assert(cgi);
 if(/*!cgi->GetNV ||*/ id != RETRO_MEMORY_SAVE_RAM)
  return 0;
 //
 uint32 size = 0;

 MDFN_IEN_SNES_FAUST::GetNV(&size); //cgi->GetNV(&size);

 return size;
}

MDFN_COLD RETRO_API void retro_cheat_reset(void)
{
 Cheats.clear();
 CheatsChanged = true;
}

MDFN_COLD RETRO_API void retro_cheat_set(unsigned index, bool enabled, const char* code)
{
 if(index >= Cheats.size())
  Cheats.resize(index + 1);
 //
 if(!enabled)
  Cheats[index] = "";
 else
  Cheats[index] = code;
 //
 CheatsChanged = true;
}
