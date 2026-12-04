#include "discord/live.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cima/json_dsl.h>

#include "discord/gateway.h"
#include "platform/platform.h"

constexpr size_t KEY_MAX = 96;

typedef struct {
  LiveStream at;
  Session *s;
  char *key;
  // what the stream's connection identifies with, 0 until discord gave them.
  Snowflake server_id, channel_id;
  char *token, *endpoint;
} Stream;

struct Live {
  Stream **streams;
  size_t nstreams;
  // the account's own, from the picker on. the screen's threads give it
  // frames and sound: it is only let go of once they stopped.
  Stream *share;
  ScreenOptions options;
  // the user picked what to share, discord was asked for the stream.
  bool picked;
  char *error;
};

// the session whose share the screen's capture feeds: one at a time. the
// serial is one more for every share, what was posted for an older is
// dropped.
static Session *sharer;
static uintptr_t share_serial;

static void changed(Session *s) {
  s->version++;

  if (s->options.on_change != nullptr) {
    s->options.on_change();
  }
}

static struct Live *live_of(Session *s) {
  if (s->live == nullptr) {
    s->live = calloc(1, sizeof *s->live);

    if (s->live == nullptr) {
      cilo_oom(sizeof *s->live);
    }
  }

  return s->live;
}

static bool gateway_ready(const Session *s) {
  return s->gateway != nullptr && gateway_status(s->gateway) == GATEWAY_READY;
}

// how discord names the stream of `user_id` in the account's call.
static void key_of(const Session *s, Snowflake user_id, char out[KEY_MAX]) {
  if (s->voice_guild_id != 0) {
    snprintf(out, KEY_MAX, "guild:%" PRIu64 ":%" PRIu64 ":%" PRIu64,
             s->voice_guild_id, s->voice_channel_id, user_id);
  }
  else {
    snprintf(out, KEY_MAX, "call:%" PRIu64 ":%" PRIu64, s->voice_channel_id,
             user_id);
  }
}

static Stream *find(const Session *s, Snowflake user_id) {
  for (size_t i = 0; s->live != nullptr && i < s->live->nstreams; i++) {
    if (s->live->streams[i]->at.user_id == user_id) {
      return s->live->streams[i];
    }
  }

  return nullptr;
}

static Stream *by_key(const Session *s, const char *key) {
  for (size_t i = 0; s->live != nullptr && key != nullptr &&
                     i < s->live->nstreams; i++) {
    if (strcmp(s->live->streams[i]->key, key) == 0) {
      return s->live->streams[i];
    }
  }

  return nullptr;
}

static void on_stream_changed(void *ctx) {
  Stream *st = ctx;

  changed(st->s);
}

// the stream's server closed it: discord is told the account left it, and
// answers with the STREAM_DELETE that lets go of it.
static void on_stream_ended(void *ctx) {
  Stream *st = ctx;

  if (gateway_ready(st->s)) {
    gateway_stream_delete(st->s->gateway, st->key);
  }
}

static Stream *add(Session *s, Snowflake user_id) {
  struct Live *l = live_of(s);
  Stream *st = calloc(1, sizeof *st);
  Stream **grown = realloc(l->streams, (l->nstreams + 1) * sizeof *grown);
  char key[KEY_MAX];

  if (st == nullptr || grown == nullptr) {
    cilo_oom(sizeof *st);
  }

  VoiceEvents events = {st, on_stream_changed, on_stream_ended};

  l->streams = grown;
  key_of(s, user_id, key);
  st->s = s;
  st->key = str_dup(key);
  st->at.user_id = user_id;
  st->at.voice = voice_new_stream(s->voice, &events);

  if (st->at.voice == nullptr) {
    free(st->key);
    free(st);
    return nullptr;
  }

  l->streams[l->nstreams++] = st;
  return st;
}

static void drop(Session *s, Stream *st) {
  struct Live *l = s->live;

  // the screen's threads hand their frames to the stream's connection.
  if (l->share == st) {
    if (sharer == s) {
      screen_stop();
      sharer = nullptr;
    }

    l->share = nullptr;
    l->picked = false;
  }

  for (size_t i = 0; i < l->nstreams; i++) {
    if (l->streams[i] == st) {
      l->streams[i] = l->streams[--l->nstreams];
      break;
    }
  }

  voice_free(st->at.voice);
  free(st->key);
  free(st->token);
  free(st->endpoint);
  free(st);
}

static void join(Session *s, Stream *st) {
  const char *session_id =
    s->gateway != nullptr ? gateway_session_id(s->gateway) : nullptr;

  if (st->server_id == 0 || st->token == nullptr || st->endpoint == nullptr ||
      session_id == nullptr) {
    return;
  }

  voice_connect(st->at.voice, st->server_id, st->channel_id, session_id,
                st->token, st->endpoint);
}

/* ========================================================================== */
/* sharing.                                                                   */
/* ========================================================================== */

static void on_frame(void *ctx, const VideoFrame *f) {
  Stream *st = ctx;

  voice_video_frame(st->at.voice, f);
}

static void on_sound(void *ctx, const float *samples, size_t frames) {
  Stream *st = ctx;

  voice_sound(st->at.voice, samples, frames);
}

// the share ended from the screen's side. the capture may still be inside
// the call that says so: it is let go of once that returned.
static void on_share_over(void *ctx) {
  if (sharer != nullptr && (uintptr_t)ctx == share_serial) {
    session_share_stop(sharer);
  }
}

static void share_over(void) {
  platform_post(on_share_over, (void *)share_serial);
}

static VideoSending sending(const ScreenOptions *o) {
  return (VideoSending){
    .most_wide = o->most_wide,
    .most_tall = o->most_tall,
    .fps = o->fps,
    .bitrate = video_bitrate(o->most_wide, o->most_tall, o->fps),
    .screen = true,
  };
}

static void on_picked(void *ctx, bool shared) {
  Stream *st = ctx;
  Session *s = st->s;

  if (!shared || !gateway_ready(s) || s->voice_channel_id == 0) {
    share_over();
    return;
  }

  VideoSending how = sending(&s->live->options);

  s->live->picked = true;
  voice_video_start(st->at.voice, &how);
  gateway_stream_create(s->gateway, s->voice_guild_id, s->voice_channel_id);
  changed(s);
}

static void on_ended(void *) {
  share_over();
}

bool session_share(Session *s, const ScreenOptions *o) {
  if (s->voice == nullptr || s->voice_channel_id == 0 ||
      voice_status(s->voice) != VOICE_CONNECTED || sharer != nullptr ||
      screen_sharing() || find(s, s->store->self_id) != nullptr) {
    return false;
  }

  struct Live *l = live_of(s);
  Stream *st = add(s, s->store->self_id);

  if (st == nullptr) {
    return false;
  }

  ScreenEvents events = {st, on_picked, on_frame, on_sound, on_ended};

  str_set(&l->error, nullptr);
  l->share = st;
  l->options = *o;
  l->picked = false;
  sharer = s;
  share_serial++;

  if (!screen_share(o, &events)) {
    drop(s, st);
    str_set(&l->error, "This system has no way to share a screen.");
    changed(s);
    return false;
  }

  changed(s);
  return true;
}

void session_share_adjust(Session *s, const ScreenOptions *o) {
  struct Live *l = s->live;

  if (l == nullptr || l->share == nullptr || sharer != s ||
      !screen_adjusts()) {
    return;
  }

  ScreenOptions before = l->options;

  l->options = *o;
  l->options.chosen = before.chosen;
  l->options.source = before.source;
  screen_adjust(&l->options);

  // another size or pace is another encoder, the sound alone is not.
  if (l->picked && (before.most_wide != o->most_wide ||
                    before.most_tall != o->most_tall ||
                    before.fps != o->fps)) {
    VideoSending how = sending(&l->options);

    voice_video_start(l->share->at.voice, &how);
  }

  changed(s);
}

void session_share_stop(Session *s) {
  Stream *st = s->live != nullptr ? s->live->share : nullptr;

  if (st == nullptr) {
    return;
  }

  if (s->live->picked && gateway_ready(s)) {
    gateway_stream_delete(s->gateway, st->key);
  }

  drop(s, st);
  changed(s);
}

bool session_sharing(const Session *s) {
  return s->live != nullptr && s->live->share != nullptr;
}

/* ========================================================================== */
/* watching.                                                                  */
/* ========================================================================== */

void session_watch(Session *s, Snowflake user_id) {
  if (s->voice == nullptr || s->voice_channel_id == 0 || !gateway_ready(s) ||
      user_id == s->store->self_id || find(s, user_id) != nullptr) {
    return;
  }

  Stream *st = add(s, user_id);

  if (st == nullptr) {
    return;
  }

  str_set(&s->live->error, nullptr);
  gateway_stream_watch(s->gateway, st->key);
  changed(s);
}

void session_unwatch(Session *s, Snowflake user_id) {
  Stream *st = find(s, user_id);

  if (st == nullptr || st == s->live->share) {
    return;
  }

  if (gateway_ready(s)) {
    gateway_stream_delete(s->gateway, st->key);
  }

  drop(s, st);
  changed(s);
}

const LiveStream *session_stream(const Session *s, Snowflake user_id) {
  const Stream *st = find(s, user_id);

  return st != nullptr ? &st->at : nullptr;
}

const char *session_stream_error(const Session *s) {
  return s->live != nullptr ? s->live->error : nullptr;
}

/* ========================================================================== */
/* what the gateway says.                                                     */
/* ========================================================================== */

static void read_stream(Stream *st, const cima_json *d) {
  const cima_json *viewers = json_get(d, "viewer_ids");

  st->at.paused = json_get_or(d, "paused", st->at.paused);

  if (viewers != nullptr) {
    st->at.viewers = json_len(viewers);
  }
}

static const char *reason_text(const char *reason) {
  static const struct {
    const char *reason, *text;
  } texts[] = {
    {"stream_full", "This stream is full."},
    {"unauthorized", "You may not watch this stream."},
    {"safety_guild_rate_limited", "This server shares too much right now."},
    {"invalid_channel", "Nothing can be shared in this channel."},
    {"parse_failed", "Discord did not find this stream."},
  };

  for (size_t i = 0; reason != nullptr && i < sizeof texts / sizeof *texts;
       i++) {
    if (strcmp(reason, texts[i].reason) == 0) {
      return texts[i].text;
    }
  }

  return nullptr;
}

void live_dispatch(Session *s, const char *type, const cima_json *d) {
  if (s->live == nullptr || strncmp(type, "STREAM_", 7) != 0) {
    return;
  }

  Stream *st = by_key(s, json_get_or(d, "stream_key", nullptr));

  if (st == nullptr) {
    return;
  }

  if (strcmp(type, "STREAM_CREATE") == 0) {
    st->server_id = snowflake_of(json_get(d, "rtc_server_id"));
    st->channel_id = snowflake_of(json_get(d, "rtc_channel_id"));
    read_stream(st, d);

    // the account's own starts paused for who watches it.
    if (st == s->live->share) {
      gateway_stream_pause(s->gateway, st->key, false);
    }

    join(s, st);
  }
  else if (strcmp(type, "STREAM_SERVER_UPDATE") == 0) {
    const char *endpoint = json_get_or(d, "endpoint", nullptr);

    str_set(&st->token, json_get_or(d, "token", nullptr));
    str_set(&st->endpoint, endpoint);

    // its server went away, another is on its way.
    if (endpoint == nullptr) {
      voice_disconnect(st->at.voice);
    }

    join(s, st);
  }
  else if (strcmp(type, "STREAM_UPDATE") == 0) {
    read_stream(st, d);
  }
  else if (strcmp(type, "STREAM_DELETE") == 0) {
    str_set(&s->live->error,
            reason_text(json_get_or(d, "reason", nullptr)));
    drop(s, st);
  }
}

void live_reset(Session *s) {
  while (s->live != nullptr && s->live->nstreams != 0) {
    drop(s, s->live->streams[0]);
  }

  if (s->live != nullptr) {
    str_set(&s->live->error, nullptr);
  }
}

void live_free(Session *s) {
  live_reset(s);

  if (s->live != nullptr) {
    free(s->live->streams);
    free(s->live);
    s->live = nullptr;
  }
}
