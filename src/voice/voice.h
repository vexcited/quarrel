#ifndef QUARREL_VOICE_VOICE_H
#define QUARREL_VOICE_VOICE_H

#include <civue/gfx.h>

#include "discord/util.h"
#include "voice/frame.h"
#include "voice/video.h"

/* ========================================================================== */
/* one call: the voice socket that sets it up, the udp socket its sound goes  */
/* through, and the microphone and speakers. the gateway says where to        */
/* connect, see session_voice_join. everything is called from the main        */
/* thread, `changed` runs on it. sound is encoded, encrypted and mixed on     */
/* threads of the call's own. a call carries a camera's pictures beside its   */
/* sound. a screen shared in it goes through a second connection, a stream,   */
/* for who shares it and for each one who watches.                            */
/* ========================================================================== */

typedef enum : uint8_t {
  VOICE_IDLE,
  // the socket is opening or the handshake is under way.
  VOICE_CONNECTING,
  VOICE_CONNECTED,
  // the connection dropped and is being taken up again.
  VOICE_RESUMING,
  // it ended for a reason voice_error tells.
  VOICE_FAILED,
} VoiceStatus;

typedef struct Voice Voice;

typedef struct {
  void *ctx;
  // the status, who speaks or the latency changed.
  void (*changed)(void *ctx);
  // discord ended the call, the account was moved out or disconnected: the
  // gateway's voice state is to be let go of.
  void (*ended)(void *ctx);
} VoiceEvents;

Voice *voice_new(Snowflake self_id, const VoiceEvents *e);
// the connection of a screen shared in `call`: its pictures, and what it
// plays, which is heard through the call's speakers. it has no microphone.
// voice_connect takes for it what the gateway's STREAM_CREATE and
// STREAM_SERVER_UPDATE gave: the server's id for the guild's and the
// channel's of the stream, with the session of the call. freeing the call
// ends it, it is still to be freed.
Voice *voice_new_stream(Voice *call, const VoiceEvents *e);
void voice_free(Voice *v);

// connects with what the gateway's VOICE_STATE_UPDATE and
// VOICE_SERVER_UPDATE gave. `guild_id` is the channel's id for a call in a
// private channel. a call under way is dropped first.
void voice_connect(Voice *v, Snowflake guild_id, Snowflake channel_id,
                   const char *session_id, const char *token,
                   const char *endpoint);
void voice_disconnect(Voice *v);

VoiceStatus voice_status(const Voice *v);
// why it failed, never null.
const char *voice_error(const Voice *v);
Snowflake voice_channel(const Voice *v);
// the round trip of the socket's last heartbeat in seconds, negative before
// the first.
double voice_latency(const Voice *v);
// whether sound is encrypted end to end.
bool voice_encrypted(const Voice *v);

// a muted microphone sends nothing, a deafened call plays nothing.
void voice_set_mute(Voice *v, bool mute);
void voice_set_deaf(Voice *v, bool deaf);
// how loud one user is heard, 0 to 2, or the screen they share when `screen`.
// kept for the next calls, see devices_user_volume.
void voice_set_volume(Voice *v, Snowflake user_id, bool screen, float volume);
// how loud the microphone is, 0 to 1, 0 while muted.
float voice_input_level(const Voice *v);
// the microphone could not be used, the call only listens.
bool voice_no_microphone(const Voice *v);
// the microphone was started and is not heard yet.
bool voice_microphone_starting(const Voice *v);

// whether sound of `user_id` came in the last moments, the account's own
// microphone for its own id.
bool voice_speaking(const Voice *v, Snowflake user_id);

/* ========================================================================== */
/* pictures: a camera's on a call, a screen's on a stream.                    */
/* ========================================================================== */

// sends the frames voice_video_frame is given from now on, as soon as the
// call is connected and for as long as it is, over its reconnections.
void voice_video_start(Voice *v, const VideoSending *how);
void voice_video_stop(Voice *v);
// pictures are going out, which they are not while the call connects.
bool voice_video_sending(const Voice *v);
// a frame of the camera or of the screen. any thread, one at a time: it
// may not be running when the call is freed.
void voice_video_frame(Voice *v, const VideoFrame *f);
// what a shared screen plays, for a stream: interleaved stereo floats at
// 48 kHz. an audio thread, nothing blocks. it may not be running when the
// stream is freed.
void voice_sound(Voice *v, const float *samples, size_t frames);

// whether `user_id` sends pictures here.
bool voice_video_from(const Voice *v, Snowflake user_id);
// what `user_id` shows right now and its size in pixels, 0 before their
// first picture came. valid until the frame being drawn is done.
civue_texture voice_picture(Voice *v, Snowflake user_id, uint32_t *width,
                            uint32_t *height);

#endif
