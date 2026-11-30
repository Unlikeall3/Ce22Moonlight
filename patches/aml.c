/*
 * moonlight-embedded · Amlogic (amcodec) видеодекодер — вариант для CoreELEC 22 (ядро 5.15, aarch64).
 * Основан на src/video/aml.c (GPLv3). Инициализация повторяет Kodi (CAMLCodec::OpenDecoder, aml-5.15.196-22.0):
 *   dec_mode = STREAM_TYPE_FRAME, video_path = FRAME_BASE_PATH_AMLVIDEO_AMVIDEO, stream_type = ES_VIDEO.
 * В оригинале эти поля стоят под #ifdef, но STREAM_TYPE_FRAME / FRAME_BASE_PATH_* — это enum, а не #define,
 * поэтому #ifdef ложен и dec_mode/video_path остаются 0 (старый режим «stream parser») —
 * на ядре 5.15 это даёт «IonVideo frame receiver allocation failed» и codec_init error.
 *
 * Настройка без пересборки (переменные окружения):
 *   ML_AML_DECMODE   frame|stream|single   (по умолчанию frame)
 *   ML_AML_PATH      0..N  номер FRAME_BASE_VIDEO_PATH (по умолчанию AMLVIDEO_AMVIDEO)
 *   ML_AML_PARAM     число-маска param (1=EXTERNAL_PTS, 2=SYNC_OUTSIDE; по умолчанию 3)
 *   ML_AML_4K2K      1 = для h264 >1080p использовать VFORMAT_H264_4K2K (по умолчанию 0)
 *   ML_AML_THREAD    auto|1|0  поток возврата буферов /dev/video10 при amlvideo в vfm (по умолчанию auto)
 *   ML_AML_PAUSE     1 = codec_pause после init (как Kodi), по умолчанию 0
 */
#include <Limelight.h>

#include <sys/utsname.h>
#include <stdio.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <codec.h>
#include <errno.h>
#include <pthread.h>

#include <linux/videodev2.h>

#include "../util.h"
#include "video.h"

#define EXTERNAL_PTS 0x01
#define SYNC_OUTSIDE 0x02
#define UCODE_IP_ONLY_PARAM 0x08
#define MAX_WRITE_ATTEMPTS 5
#define EAGAIN_SLEEP_TIME 2 * 1000

/* необязательные функции libamcodec (есть в сборке CoreELEC; если нет — пропускаем) */
extern int codec_set_video_delay_limited_ms(codec_para_t *pcodec, int delay_ms) __attribute__((weak));
extern int codec_set_cntl_mode(codec_para_t *pcodec, unsigned int mode) __attribute__((weak));

static codec_para_t codecParam;
static pthread_t displayThread;
static int videoFd = -1;
static volatile bool done = false;
static bool threadStarted = false;
void *pkt_buf = NULL;
size_t pkt_buf_size = 0;
static unsigned long long wrTotal = 0, wrUnits = 0;

static const char *envs(const char *n, const char *d) { const char *v = getenv(n); return (v && *v) ? v : d; }

static int sysw(const char *path, const char *val) {
  int fd = open(path, O_WRONLY);
  if (fd < 0) { fprintf(stderr, "[aml] %s: open: %d\n", path, errno); return -1; }
  int r = write(fd, val, strlen(val));
  close(fd);
  return r < 0 ? -1 : 0;
}

void* aml_display_thread(void* unused) {
  while (!done) {
    struct v4l2_buffer vbuf = { 0 };
    vbuf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;

    if (ioctl(videoFd, VIDIOC_DQBUF, &vbuf) < 0) {
      if (errno == EAGAIN) {
        usleep(500);
        continue;
      }
      fprintf(stderr, "VIDIOC_DQBUF failed: %d\n", errno);
      break;
    }

    if (ioctl(videoFd, VIDIOC_QBUF, &vbuf) < 0) {
      fprintf(stderr, "VIDIOC_QBUF failed: %d\n", errno);
      break;
    }
  }
  printf("Display thread terminated\n");
  return NULL;
}

int aml_setup(int videoFormat, int width, int height, int redrawRate, void* context, int drFlags) {
  memset(&codecParam, 0, sizeof(codecParam));
  done = false;
  threadStarted = false;

  codecParam.handle             = -1;
  codecParam.cntl_handle        = -1;
  codecParam.audio_utils_handle = -1;
  codecParam.sub_handle         = -1;
  codecParam.has_video          = 1;
  codecParam.noblock            = 0;
  codecParam.stream_type        = STREAM_TYPE_ES_VIDEO;
  codecParam.am_sysinfo.param   = 0;

  /* как в Kodi (CE22) */
  const char *dm = envs("ML_AML_DECMODE", "frame");
  if (!strcmp(dm, "stream"))      codecParam.dec_mode = STREAM_TYPE_STREAM;
  else if (!strcmp(dm, "single")) codecParam.dec_mode = STREAM_TYPE_SINGLE;
  else                            codecParam.dec_mode = STREAM_TYPE_FRAME;
  codecParam.video_path = (enum FRAME_BASE_VIDEO_PATH) atoi(envs("ML_AML_PATH", "-1")) ;
  if (atoi(envs("ML_AML_PATH", "-1")) < 0)
    codecParam.video_path = FRAME_BASE_PATH_AMLVIDEO_AMVIDEO;
  codecParam.dv_enable = 0;

  if (videoFormat & VIDEO_FORMAT_MASK_H264) {
    if ((width > 1920 || height > 1080) && atoi(envs("ML_AML_4K2K", "0"))) {
      codecParam.video_type = VFORMAT_H264_4K2K;
      codecParam.am_sysinfo.format = VIDEO_DEC_FORMAT_H264_4K2K;
    } else {
      codecParam.video_type = VFORMAT_H264;
      codecParam.am_sysinfo.format = VIDEO_DEC_FORMAT_H264;
    }
  } else if (videoFormat & VIDEO_FORMAT_MASK_H265) {
    codecParam.video_type = VFORMAT_HEVC;
    codecParam.am_sysinfo.format = VIDEO_DEC_FORMAT_HEVC;
#ifdef CODEC_TAG_AV1
  } else if (videoFormat & VIDEO_FORMAT_MASK_AV1) {
    codecParam.video_type = VFORMAT_AV1;
    codecParam.am_sysinfo.format = VIDEO_DEC_FORMAT_AV1;
#endif
  } else {
    printf("Video format not supported\n");
    return -1;
  }

  codecParam.am_sysinfo.width = width;
  codecParam.am_sysinfo.height = height;
  codecParam.am_sysinfo.rate = 96000 / redrawRate;
  codecParam.am_sysinfo.param = (void*) ((size_t) strtoul(envs("ML_AML_PARAM", "3"), NULL, 0));

  fprintf(stderr, "[aml] setup %dx%d@%d fmt=0x%x video_type=%d sysinfo.format=%u rate=%u dec_mode=%d video_path=%d param=%zu "
          "sizeof(codec_para_t)=%zu\n", width, height, redrawRate, videoFormat, (int) codecParam.video_type,
          codecParam.am_sysinfo.format, codecParam.am_sysinfo.rate, (int) codecParam.dec_mode, (int) codecParam.video_path,
          (size_t) codecParam.am_sysinfo.param, sizeof(codec_para_t));

  /* как Kodi: не привязываем воспроизведение к tsync */
  sysw("/sys/class/tsync/enable", "0");

  int ret;
  if ((ret = codec_init(&codecParam)) != 0) {
    fprintf(stderr, "codec_init error: %x\n", ret);
    return -2;
  }
  fprintf(stderr, "[aml] codec_init ok, handle=%d cntl=%d\n", codecParam.handle, codecParam.cntl_handle);

  if (atoi(envs("ML_AML_PAUSE", "0")))
    codec_pause(&codecParam);
  if (codec_set_cntl_mode)
    codec_set_cntl_mode(&codecParam, 0 /* TRICKMODE_NONE */);
  if (codec_set_video_delay_limited_ms)
    codec_set_video_delay_limited_ms(&codecParam, 1000);

  if ((ret = codec_set_freerun_mode(&codecParam, 1)) != 0) {
    fprintf(stderr, "Can't set Freerun mode: %x\n", ret);
    return -2;
  }
  sysw("/sys/class/video/freerun_mode", "1");

  char vfm_map[2048] = {};
  char* eol;
  const char *thr = envs("ML_AML_THREAD", "auto");
  if (read_file("/sys/class/vfm/map", vfm_map, sizeof(vfm_map) - 1) > 0 && (eol = strchr(vfm_map, '\n'))) {
    *eol = 0;
    printf("VFM map: %s\n", vfm_map);
    fprintf(stderr, "[aml] VFM map: %s\n", vfm_map);
    if (!strcmp(thr, "1") || (!strcmp(thr, "auto") && strstr(vfm_map, "amlvideo"))) {
      printf("Using display thread for amlvideo pipeline\n");
      videoFd = open("/dev/video10", O_RDONLY | O_NONBLOCK);
      if (videoFd < 0) {
        /* на CE22 /dev/video10 бывает недоступен — не фатально */
        fprintf(stderr, "[aml] /dev/video10 open failed: %d (продолжаем без потока)\n", errno);
      } else {
        pthread_create(&displayThread, NULL, aml_display_thread, NULL);
        threadStarted = true;
      }
    }
  }

  ensure_buf_size(&pkt_buf, &pkt_buf_size, INITIAL_DECODER_BUFFER_SIZE);
  return 0;
}

void aml_cleanup() {
  fprintf(stderr, "[aml] cleanup: units=%llu bytes=%llu\n", wrUnits, wrTotal);
  done = true;
  if (threadStarted)
    pthread_join(displayThread, NULL);
  if (videoFd >= 0)
    close(videoFd);
  videoFd = -1;

  codec_close(&codecParam);
  sysw("/sys/class/tsync/enable", "1");
  free(pkt_buf);
  pkt_buf = NULL;
  pkt_buf_size = 0;
}

int aml_submit_decode_unit(PDECODE_UNIT decodeUnit) {
  ensure_buf_size(&pkt_buf, &pkt_buf_size, decodeUnit->fullLength);

  int written = 0, length = 0, errCounter = 0, api;
  PLENTRY entry = decodeUnit->bufferList;
  do {
    memcpy((char*) pkt_buf + length, entry->data, entry->length);
    length += entry->length;
    entry = entry->next;
  } while (entry != NULL);

  codec_checkin_pts(&codecParam, decodeUnit->presentationTimeMs);
  while (length > 0) {
    api = codec_write(&codecParam, (char*) pkt_buf + written, length);
    if (api < 0) {
      if (errno != EAGAIN) {
        fprintf(stderr, "codec_write() error: %x %d\n", errno, api);
        codec_reset(&codecParam);
        break;
      } else {
        if (++errCounter == MAX_WRITE_ATTEMPTS) {
          fprintf(stderr, "codec_write() timeout\n");
          break;
        }
        usleep(EAGAIN_SLEEP_TIME);
      }
    } else {
      written += api;
      length -= api;
    }
  }
  wrUnits++;
  wrTotal += (unsigned) written;
  if (wrUnits == 1 || wrUnits == 60)
    fprintf(stderr, "[aml] unit #%llu: %d bytes written, left %d\n", wrUnits, written, length);

  return length ? DR_NEED_IDR : DR_OK;
}

DECODER_RENDERER_CALLBACKS decoder_callbacks_aml = {
  .setup = aml_setup,
  .cleanup = aml_cleanup,
  .submitDecodeUnit = aml_submit_decode_unit,

  // We may delay in aml_submit_decode_unit() for a while, so we can't set CAPABILITY_DIRECT_SUBMIT
  .capabilities = CAPABILITY_REFERENCE_FRAME_INVALIDATION_HEVC,
};
