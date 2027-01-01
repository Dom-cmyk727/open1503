# The part of FFmpeg that reads the game's movies: the Bink container with its video and audio, and
# JPEG for the picture shows of the add-on. The files listed here of the pinned, unmodified release
# (LGPL-2.1-or-later, no GPL parts) are compiled as plain C on every platform, in place of FFmpeg's
# own configure and make. After a change of version: take the list from a link map of its own build.
# FFmpeg 8.1.4 (2026-11-30); the hash of the archive signed with the release key
# FCF986EA15E6E293A5644F10B4322F04D67658D8.
FetchContent_Declare(ffmpeg
  URL https://ffmpeg.org/releases/ffmpeg-8.1.4.tar.xz
  URL_HASH SHA256=8155bdaf6640bfcec206d543a152832d1737a225eb64edf7d9e4f912f0f04bac
  SOURCE_SUBDIR no-cmake)
FetchContent_MakeAvailable(ffmpeg)
enable_language(C)

set(_ff ${ffmpeg_SOURCE_DIR})
set(_ff_gen ${CMAKE_BINARY_DIR}/ffmpeg)
set(_ff_avcodec allcodecs avcodec binkaudio binkdsp bink bitstream_filters bitstream blockdsp bsf
  codec_desc codec_par decode encode exif faanidct get_buffer hpeldsp idctdsp jpegtables jrevdct
  mathtables mjpegdec_common mjpegdec options packet parser parsers profiles raw simple_idct
  threadprogress tiff_common to_upper4 utils vlc wma_freqs)
set(_ff_avformat allformats avformat aviobuf avio bink demux demux_utils file format id3v1 id3v2
  metadata options protocols seek urldecode url utils)
set(_ff_avutil avsscanf avstring bprint buffer channel_layout container_fifo cpu crc dict display
  error eval fifo file_open frame hwcontext iamf imgutils log log2_tab mastering_display_metadata mathematics
  mem opt parseutils pixdesc random_seed rational refstruct reverse samplefmt sha side_data
  slicethread stereo3d timecode_internal time timestamp tx_double tx_float tx_int32 tx utils)
set(_ff_files)
foreach(_lib avcodec avformat avutil)
  foreach(_f IN LISTS _ff_${_lib})
    list(APPEND _ff_files ${_ff}/lib${_lib}/${_f}.c)
  endforeach()
endforeach()

# config.h: every setting the sources ask for is 0, but for these.
set(_ff_on CONFIG_BINK_DECODER CONFIG_MJPEG_DECODER CONFIG_BINKAUDIO_DCT_DECODER CONFIG_BINK_DEMUXER
  CONFIG_FILE_PROTOCOL CONFIG_AVFORMAT CONFIG_AVCODEC CONFIG_AVUTIL CONFIG_DECODERS CONFIG_DEMUXERS
  CONFIG_PROTOCOLS CONFIG_BLOCKDSP CONFIG_FAAN CONFIG_FAANIDCT CONFIG_HPELDSP CONFIG_IDCTDSP
  CONFIG_JPEGTABLES CONFIG_WMA_FREQS CONFIG_IAMF CONFIG_SAFE_BITSTREAM_READER CONFIG_STATIC
  HAVE_ATANF HAVE_ATAN2F HAVE_CBRT HAVE_CBRTF HAVE_COPYSIGN HAVE_COSF HAVE_ERF HAVE_EXP2 HAVE_EXP2F
  HAVE_EXPF HAVE_HYPOT HAVE_ISFINITE HAVE_ISINF HAVE_ISNAN HAVE_LDEXPF HAVE_LLRINT HAVE_LLRINTF
  HAVE_LOG2 HAVE_LOG2F HAVE_LOG10F HAVE_LRINT HAVE_LRINTF HAVE_POWF HAVE_RINT HAVE_ROUND HAVE_ROUNDF
  HAVE_SINF HAVE_TRUNC HAVE_TRUNCF HAVE_ACCESS HAVE_ISATTY)
if(WIN32)
  list(APPEND _ff_on HAVE_DOS_PATHS HAVE_IO_H HAVE_DIRECT_H HAVE_WINDOWS_H HAVE_ALIGNED_MALLOC HAVE_SLEEP
    HAVE_GETSYSTEMTIMEASFILETIME)
else()
  list(APPEND _ff_on HAVE_UNISTD_H HAVE_SYS_TIME_H HAVE_DIRENT_H HAVE_CLOCK_GETTIME HAVE_FCNTL
    HAVE_GETTIMEOFDAY HAVE_GMTIME_R HAVE_LOCALTIME_R HAVE_LSTAT HAVE_NANOSLEEP HAVE_POSIX_MEMALIGN
    HAVE_STRERROR_R HAVE_USLEEP)
endif()
set(_ff_config "#ifndef FFMPEG_CONFIG_H\n#define FFMPEG_CONFIG_H\n\
#define FFMPEG_CONFIGURATION \"cmake/Ffmpeg.cmake\"\n\
#define FFMPEG_LICENSE \"LGPL version 2.1 or later\"\n#define CONFIG_THIS_YEAR 2026\n\
#define FFMPEG_DATADIR \"\"\n#define AVCONV_DATADIR \"\"\n#define CC_IDENT \"\"\n\
#define OS_NAME \"\"\n#define EXTERN_PREFIX \"\"\n#define EXTERN_ASM\n#define BUILDSUF \"\"\n\
#define SLIBSUF \"\"\n#define SWS_MAX_FILTER_SIZE 256\n")
file(GLOB _ff_read ${_ff}/libavutil/*.h ${_ff}/libavcodec/*.h ${_ff}/libavformat/*.h
  ${_ff}/libavcodec/*_template.c ${_ff}/libavutil/*_template.c)
set(_ff_names)
foreach(_f IN LISTS _ff_read _ff_files)
  file(READ ${_f} _text)
  string(REGEX MATCHALL "(ARCH|HAVE|CONFIG)_[A-Z0-9_]+" _found "${_text}")
  list(APPEND _ff_names ${_found})
  list(REMOVE_DUPLICATES _ff_names)
endforeach()
list(REMOVE_ITEM _ff_names CONFIG_H CONFIG_THIS_YEAR CONFIG_COMPONENTS_H)
list(SORT _ff_names)
foreach(_name IN LISTS _ff_names)
  if(_name IN_LIST _ff_on)
    string(APPEND _ff_config "#define ${_name} 1\n")
  else()
    string(APPEND _ff_config "#define ${_name} 0\n")
  endif()
endforeach()
file(CONFIGURE OUTPUT ${_ff_gen}/config.h CONTENT "${_ff_config}#endif\n" @ONLY)
file(CONFIGURE OUTPUT ${_ff_gen}/config_components.h CONTENT "/* all in config.h */\n" @ONLY)
file(CONFIGURE OUTPUT ${_ff_gen}/include/libavutil/avconfig.h CONTENT
  "#ifndef AVUTIL_AVCONFIG_H\n#define AVUTIL_AVCONFIG_H\n#define AV_HAVE_BIGENDIAN 0\n\
#define AV_HAVE_FAST_UNALIGNED 0\n#endif\n" @ONLY)
file(CONFIGURE OUTPUT ${_ff_gen}/include/libavutil/ffversion.h CONTENT
  "#define FFMPEG_VERSION \"8.1.4\"\n" @ONLY)
# The registries: file, type, name and entries.
foreach(_l
    "avcodec/codec_list|FFCodec|codec_list|&ff_bink_decoder, &ff_mjpeg_decoder, &ff_binkaudio_dct_decoder, "
    "avcodec/parser_list|FFCodecParser|parser_list|"
    "avcodec/bsf_list|FFBitStreamFilter|bitstream_filters|"
    "avformat/demuxer_list|FFInputFormat|demuxer_list|&ff_bink_demuxer, "
    "avformat/muxer_list|FFOutputFormat|muxer_list|"
    "avformat/protocol_list|URLProtocol|url_protocols|&ff_file_protocol, ")
  string(REPLACE "|" ";" _l "${_l}")
  list(GET _l 0 _file)
  list(GET _l 1 _type)
  list(GET _l 2 _name)
  list(GET _l 3 _entries)
  file(CONFIGURE OUTPUT ${_ff_gen}/lib${_file}.c CONTENT
    "static const ${_type} *const ${_name}[] = {${_entries}NULL};\n" @ONLY)
endforeach()

add_library(anno_ffmpeg STATIC ${_ff_files})
set_target_properties(anno_ffmpeg PROPERTIES C_STANDARD 11 C_EXTENSIONS ON
  POSITION_INDEPENDENT_CODE ON)
target_include_directories(anno_ffmpeg PRIVATE ${_ff_gen} ${_ff_gen}/libavcodec
  ${_ff_gen}/libavformat ${_ff}/libavcodec)
target_include_directories(anno_ffmpeg SYSTEM PUBLIC ${_ff} ${_ff_gen}/include)
target_compile_definitions(anno_ffmpeg PRIVATE HAVE_AV_CONFIG_H _FILE_OFFSET_BITS=64
  _LARGEFILE_SOURCE)
if(WIN32)
  target_compile_definitions(anno_ffmpeg PRIVATE _WIN32_WINNT=0x0A00 WIN32_LEAN_AND_MEAN NOMINMAX
    _USE_MATH_DEFINES _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS)
  target_link_libraries(anno_ffmpeg PRIVATE bcrypt)
else()
  target_compile_definitions(anno_ffmpeg PRIVATE _GNU_SOURCE _DARWIN_C_SOURCE)
  target_link_libraries(anno_ffmpeg PUBLIC m)
endif()
if(MSVC)
  # Visual C++ has no C11 atomics by default; FFmpeg brings a replacement.
  target_include_directories(anno_ffmpeg PRIVATE ${_ff}/compat/atomics/win32)
  target_compile_options(anno_ffmpeg PRIVATE /utf-8 /W0)
else()
  target_compile_options(anno_ffmpeg PRIVATE -w -fno-math-errno -fno-signed-zeros)
endif()
set(ANNO_HAVE_MOVIES ON)
