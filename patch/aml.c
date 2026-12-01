/*
 * This file is part of Moonlight Embedded.
 *
 * Copyright (C) 2015-2017 Iwan Timmer
 * Copyright (C) 2016 OtherCrashOverride, Daniel Mehrwald
 *
 * Moonlight is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 3 of the License, or
 * (at your option) any later version.
 *
 * Moonlight is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Moonlight; if not, see <http://www.gnu.org/licenses/>.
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
#include <time.h>

#include <linux/videodev2.h>

#include "../util.h"
#include "video.h"

#define SYNC_OUTSIDE 0x02
#ifndef EXTERNAL_PTS
#define EXTERNAL_PTS 0x01
#endif
#define UCODE_IP_ONLY_PARAM 0x08
#define MAX_WRITE_ATTEMPTS 5
#define EAGAIN_SLEEP_TIME 2 * 1000

static codec_para_t codecParam = { 0 };
static pthread_t displayThread;
static int videoFd = -1;
static volatile bool done = false;
void *pkt_buf = NULL;
size_t pkt_buf_size = 0;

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

/* ---- CoreELEC 22 (ядро 5.15): Kodi декодирует через frame-режим (VDEC_TYPE_FRAME_BLOCK), а старый
 * stream-parser путь требует ionvideo, которого в ядре нет («IonVideo frame receiver allocation failed»).
 * Поэтому пробуем по очереди несколько вариантов (dec_mode, video_path); рабочий выводится в журнал.
 * Принудительно выбрать вариант: переменная окружения MOONLIGHT_AML_ATTEMPT=N (0..). */
typedef struct { const char *name; int frame; int path; int has_path; int param; } aml_try_t;

static void aml_fill(int videoFormat, int width, int height, int redrawRate, const aml_try_t *t) {
  memset(&codecParam, 0, sizeof(codecParam));
  codecParam.handle             = -1;
  codecParam.cntl_handle        = -1;
  codecParam.audio_utils_handle = -1;
  codecParam.sub_handle         = -1;
  codecParam.has_video          = 1;
  codecParam.noblock            = 0;
  codecParam.stream_type        = STREAM_TYPE_ES_VIDEO;
  codecParam.am_sysinfo.param   = 0;
  /* ВАЖНО: STREAM_TYPE_FRAME и FRAME_BASE_PATH_* — это значения enum, а не макросы, поэтому #ifdef к ним
   * неприменим (из-за этого прежние сборки всегда уходили в старый stream-parser). Kodi (CoreELEC, AMLCodec.cpp)
   * делает ровно так: dec_mode = STREAM_TYPE_FRAME, video_path = FRAME_BASE_PATH_AMLVIDEO_AMVIDEO. */
  if (t->frame)
    codecParam.dec_mode         = STREAM_TYPE_FRAME;
  if (t->has_path)
    codecParam.video_path       = t->path;

  if (videoFormat & VIDEO_FORMAT_MASK_H264) {
    /* VFORMAT_H264_4K2K на этом ядре не поддерживается («amstream_port_init, unsupport format 10»);
     * Kodi тоже берёт его только при aml_support_h264_4k2k(). Для любого разрешения — обычный H264. */
    codecParam.video_type = VFORMAT_H264;
    codecParam.am_sysinfo.format = VIDEO_DEC_FORMAT_H264;
  } else if (videoFormat & VIDEO_FORMAT_MASK_H265) {
    codecParam.video_type = VFORMAT_HEVC;
    codecParam.am_sysinfo.format = VIDEO_DEC_FORMAT_HEVC;
#ifdef CODEC_TAG_AV1
  } else if (videoFormat & VIDEO_FORMAT_MASK_AV1) {
    codecParam.video_type = VFORMAT_AV1;
    codecParam.am_sysinfo.format = VIDEO_DEC_FORMAT_AV1;
#endif
  }
  codecParam.am_sysinfo.width = width;
  codecParam.am_sysinfo.height = height;
  codecParam.am_sysinfo.rate = 96000 / redrawRate;
  codecParam.am_sysinfo.param = (void*) (size_t) t->param;
}

int aml_setup(int videoFormat, int width, int height, int redrawRate, void* context, int drFlags) {
  if (!(videoFormat & (VIDEO_FORMAT_MASK_H264 | VIDEO_FORMAT_MASK_H265 | VIDEO_FORMAT_MASK_AV1))) {
    printf("Video format not supported\n");
    return -1;
  }

  printf("AML: setup videoFormat=0x%x %dx%d@%d\n", videoFormat, width, height, redrawRate);
  fflush(stdout);
  aml_try_t tries[8];
  int n = 0;
  tries[n++] = (aml_try_t){ "frame + amlvideo->amvideo, param 0", 1, FRAME_BASE_PATH_AMLVIDEO_AMVIDEO, 1, 0 };
  tries[n++] = (aml_try_t){ "frame + amlvideo->amvideo, EXTERNAL_PTS (как Kodi)", 1, FRAME_BASE_PATH_AMLVIDEO_AMVIDEO, 1, EXTERNAL_PTS };
  tries[n++] = (aml_try_t){ "frame + amlvideo->amvideo, EXTERNAL_PTS|SYNC_OUTSIDE", 1, FRAME_BASE_PATH_AMLVIDEO_AMVIDEO, 1, EXTERNAL_PTS | SYNC_OUTSIDE };
  tries[n++] = (aml_try_t){ "frame (путь по умолчанию)", 1, 0, 0, 0 };
  tries[n++] = (aml_try_t){ "stream-parser (старый)", 0, 0, 0, SYNC_OUTSIDE };

  int first = 0, last = n - 1;
  /* HEVC в Kodi всегда идёт с param=EXTERNAL_PTS и nal_skip_policy=2 — начинаем с этого варианта */
  if (videoFormat & VIDEO_FORMAT_MASK_H265) {
    first = 1;
    FILE *nf = fopen("/sys/module/amvdec_h265/parameters/nal_skip_policy", "w");
    if (nf) { fputs("2", nf); fclose(nf); }
  }
  const char *force = getenv("MOONLIGHT_AML_ATTEMPT");
  if (force && *force) {
    first = last = atoi(force);
    if (first < 0 || first >= n) first = last = 0;
  }

  int ret = -1, used = -1;
  for (int i = first; i <= last; i++) {
    aml_fill(videoFormat, width, height, redrawRate, &tries[i]);
    printf("AML: вариант %d/%d: %s\n", i, n - 1, tries[i].name);
    fflush(stdout);
    ret = codec_init(&codecParam);
    if (ret == 0) { used = i; break; }
    fprintf(stderr, "codec_init error: %x (вариант %d)\n", ret, i);
    codec_close(&codecParam);
  }
  if (used < 0)
    return -2;
  printf("AML: декодер запущен, вариант %d (%s)\n", used, tries[used].name);

  if ((ret = codec_set_freerun_mode(&codecParam, 1)) != 0) {
    fprintf(stderr, "Can't set Freerun mode: %x\n", ret);
    return -2;
  }

  {
    char vfm_map[2048] = {};
    char* eol;
    if (read_file("/sys/class/vfm/map", vfm_map, sizeof(vfm_map) - 1) > 0 && (eol = strchr(vfm_map, '\n'))) {
      *eol = 0;
      printf("VFM map: %s\n", vfm_map);
    }
  }

  /* Поток кадров amlvideo нужно вычитывать, иначе декодер встанет. Если /dev/video10 нет — работаем без него. */
  videoFd = open("/dev/video10", O_RDONLY | O_NONBLOCK);
  if (videoFd < 0) {
    fprintf(stderr, "AML: /dev/video10 недоступен (%d) — продолжаем без потока кадров\n", errno);
  } else {
    pthread_create(&displayThread, NULL, aml_display_thread, NULL);
  }

  ensure_buf_size(&pkt_buf, &pkt_buf_size, INITIAL_DECODER_BUFFER_SIZE);
  return 0;
}

void aml_cleanup() {
  if (videoFd >= 0) {
    done = true;
    pthread_join(displayThread, NULL);
    close(videoFd);
  }

  codec_close(&codecParam);
  free(pkt_buf);
}

static unsigned long statFrames = 0, statBytes = 0;
static time_t statT = 0;

int aml_submit_decode_unit(PDECODE_UNIT decodeUnit) {
  statFrames++;
  statBytes += decodeUnit->fullLength;
  time_t nowT = time(NULL);
  if (!statT) statT = nowT;
  if (nowT - statT >= 5) {
    fprintf(stderr, "AML: %lu кадров/с, %lu кбит/с\n", statFrames / (nowT - statT), (statBytes * 8 / 1000) / (nowT - statT));
    statFrames = statBytes = 0;
    statT = nowT;
  }

  ensure_buf_size(&pkt_buf, &pkt_buf_size, decodeUnit->fullLength);

  int written = 0, length = 0, errCounter = 0, api;
  PLENTRY entry = decodeUnit->bufferList;
  do {
    memcpy(pkt_buf+length, entry->data, entry->length);
    length += entry->length;
    entry = entry->next;
  } while (entry != NULL);

  codec_checkin_pts(&codecParam, (unsigned)(decodeUnit->presentationTimeUs / 1000));
  while (length > 0) {
    api = codec_write(&codecParam, pkt_buf+written, length);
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

  return length ? DR_NEED_IDR : DR_OK;
}

DECODER_RENDERER_CALLBACKS decoder_callbacks_aml = {
  .setup = aml_setup,
  .cleanup = aml_cleanup,
  .submitDecodeUnit = aml_submit_decode_unit,

  // We may delay in aml_submit_decode_unit() for a while, so we can't set CAPABILITY_DIRECT_SUBMIT
  .capabilities = CAPABILITY_REFERENCE_FRAME_INVALIDATION_HEVC,
};
