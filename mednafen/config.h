/* Changed by Couch Plays (https://github.com/couchplays/supafaust, branch couchplays) on 2026-12-11:
 * no PTHREAD_AFFINITY_NP and no HAVE_SEM_TIMEDWAIT when building with Emscripten (__EMSCRIPTEN__).
 * Our changes are distributed under the GNU GPL version 2 or (at your option) any later version, like the rest of this project (COPYING). */
#define MDFN_DISABLE_PICPIE_ERRWARN 1
#define MDFN_SNES_FAUST_SUPAFAUST 1
#define MDFN_SNES_FAUST_SPC700_IPL_HLE 1
#define MDFN_SNES_FAUST_SKETCHYSPC700OPT 1
//#define MDFN_SNES_FAUST_SKETCHYPPUOPT 1

#if !defined(__SWITCH__) && !defined(HAVE_LIBNX) && !defined(__EMSCRIPTEN__)
#define HAVE_SEM_TIMEDWAIT 1
#endif

#if !defined(ANDROID) && !defined(__APPLE__) && !defined(__SWITCH__) && !defined(HAVE_LIBNX) && !defined(__EMSCRIPTEN__)
#define PTHREAD_AFFINITY_NP cpu_set_t
#endif

#define MEDNAFEN_VERSION "1.29.0"
#define MEDNAFEN_VERSION_NUMERIC 0x00102900

#define WANT_SNES_FAUST_EMU 1

#if PSS_STYLE == 2
//#if defined(_MSC_VER) || defined(_WIN32)
// #define WIN32
//#endif
 #define PSS "\\"
 #define MDFN_PS '\\'
#elif PSS_STYLE == 1
 #define PSS "/"
 #define MDFN_PS '/'
#endif

