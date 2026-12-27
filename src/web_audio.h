/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef SNAJPAGENT_WEB_AUDIO_H
#define SNAJPAGENT_WEB_AUDIO_H

/* One browser callback at a time. Both peers run on this machine. The browser
 * echoes the mute generation with each input block; older samples never cross
 * an unmute boundary. Wire PCM is little-endian, 24 kHz. */
#define SNAG_WEB_FRAMES 512u
#define SNAG_WEB_BLOCK (4u + 2u * SNAG_WEB_FRAMES)
#ifdef __ANDROID__
/* Android shells cannot create socket files. Use the same abstract name on
 * both sides and require a matching kernel peer UID before exchanging PCM. */
#define SNAG_WEB_PATH "@snajpagent-audio-%s"
#else
#define SNAG_WEB_DIR "/tmp/snajpagent-audio-"
#define SNAG_WEB_PATH SNAG_WEB_DIR "%s/pcm"
#endif

#endif
