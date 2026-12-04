#include <gio/gio.h>
#include <gio/gunixfdlist.h>
#include <spa/param/audio/format-utils.h>
#include <spa/param/video/format-utils.h>
#include <spa/pod/builder.h>
#include <stddefer.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "pipe.h"
#include "platform/platform.h"
#include "voice/screen.h"

/* ========================================================================== */
/* a screen or a window through org.freedesktop.portal.ScreenCast: the        */
/* desktop shows its own picker, then hands a connection to pipewire with one */
/* node to read pictures from. what the machine plays is no part of it: a     */
/* stream of this process is linked to every other application's playback.    */
/* ========================================================================== */

#define PORTAL "org.freedesktop.portal.Desktop"
#define OBJECT "/org/freedesktop/portal/desktop"
#define CAST "org.freedesktop.portal.ScreenCast"

// the portal's numbers.
constexpr uint32_t KIND_MONITOR = 1, KIND_WINDOW = 2, CURSOR_EMBEDDED = 2;
// a still screen is sent again this often, in microseconds.
constexpr uint64_t STILL = 400000;

typedef enum : uint8_t {
  IDLE,
  ASKING,
  SHARING
} Phase;

// which of the stream's two channels a port plays into.
enum : uint8_t {
  LEFT = 1,
  RIGHT = 2
};

// what pipewire holds that the sound is made of.
typedef struct {
  enum : uint8_t {
    CLIENT,
    NODE,
    PORT
  } kind;

  uint32_t id;
  // the client of a node, the node of a port.
  uint32_t owner;
  // a client of this process, or a node named as one of its own.
  bool ours;
  // a node an application plays through.
  bool plays;
  // a port sound comes out of, and whether it only repeats another.
  bool out, monitor;
  uint8_t sides;
} Thing;

typedef struct Link Link;

struct Link {
  Link *next;
  uint32_t from, to;
  // null once pipewire refused it or took it away: it is not made again
  // while both ports are there.
  struct pw_proxy *proxy;
  struct spa_hook listener;
};

static struct {
  // on the main thread.
  Phase phase;
  ScreenOptions o;
  ScreenEvents e;
  // counts the shares, to tell what an older one left behind.
  uint32_t run;
  GDBusConnection *bus;
  GCancellable *cancel;
  char *session, *request;
  guint on_response, on_closed;
  void (*then)(GVariant *results);
  uint32_t kinds, cursors, version, node;

  // on the loop's thread, the lock held. the pictures come over a
  // connection of the portal's.
  struct pw_core *core;
  struct pw_stream *stream;
  struct spa_hook core_listener, stream_listener;
  struct spa_video_info_raw format;
  struct spa_source *timer;
  // the last picture, its rows packed, and whether it was sent yet.
  VideoFrame kept;
  uint8_t *pixels;
  size_t cap;
  bool fresh;
  // when the next picture may go, to send no more than asked.
  uint64_t due;

  // the sound comes over the connection everything else shares.
  struct pw_stream *sound;
  struct pw_registry *registry;
  struct spa_hook sound_listener, registry_listener, shared_listener;
  // every global was listed once: a node is known before its ports from
  // then on, and a client before its nodes.
  int listing;
  bool listed;
  uint32_t client;
  Thing *things;
  size_t nthings, things_cap;
  Link *links;
} S;

static uint64_t now(void) {
  struct timespec t;

  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}

static void *run_of(void) {
  return (void *)(uintptr_t)S.run;
}

static bool stale(void *run) {
  return (uint32_t)(uintptr_t)run != S.run;
}

/* ========================================================================== */
/* the sound: everything other applications play. the monitor of the          */
/* speakers would also hold the call, sent back to who is in it. instead a    */
/* stream that connects to nothing by itself gets a link from each playback   */
/* stream that is not this process's, as they come and go. venmic does the    */
/* same for vesktop.                                                          */
/* ========================================================================== */

static Thing *thing(uint32_t id, uint8_t kind) {
  for (size_t i = 0; i < S.nthings; i++) {
    if (S.things[i].id == id && S.things[i].kind == kind) {
      return &S.things[i];
    }
  }

  return nullptr;
}

static void unlink_dead(Link *l) {
  if (l->proxy != nullptr) {
    spa_hook_remove(&l->listener);
    pw_proxy_destroy(l->proxy);
    l->proxy = nullptr;
  }
}

static void on_link_removed(void *data) {
  unlink_dead(data);
}

static void on_link_error(void *data, int, int, const char *) {
  unlink_dead(data);
}

static const struct pw_proxy_events link_events = {
  PW_VERSION_PROXY_EVENTS,
  .removed = on_link_removed,
  .error = on_link_error,
};

static void link_ports(const Thing *from, const Thing *to) {
  for (Link *l = S.links; l != nullptr; l = l->next) {
    if (l->from == from->id && l->to == to->id) {
      return;
    }
  }

  Link *l = calloc(1, sizeof *l);
  struct pw_properties *props = pw_properties_new(nullptr, nullptr);

  if (l == nullptr || props == nullptr) {
    free(l);
    pw_properties_free(props);
    return;
  }

  pw_properties_setf(props, PW_KEY_LINK_OUTPUT_NODE, "%u", from->owner);
  pw_properties_setf(props, PW_KEY_LINK_OUTPUT_PORT, "%u", from->id);
  pw_properties_setf(props, PW_KEY_LINK_INPUT_NODE, "%u", to->owner);
  pw_properties_setf(props, PW_KEY_LINK_INPUT_PORT, "%u", to->id);

  // a link of this connection's goes away with it.
  l->proxy =
    pw_core_create_object(pipe_core(), "link-factory", PW_TYPE_INTERFACE_Link,
                          PW_VERSION_LINK, &props->dict, 0);
  pw_properties_free(props);

  if (l->proxy != nullptr) {
    pw_proxy_add_listener(l->proxy, &l->listener, &link_events, l);
  }

  l->from = from->id;
  l->to = to->id;
  l->next = S.links;
  S.links = l;
}

// whether what this node plays is another application's.
static bool foreign(const Thing *node, uint32_t mine) {
  if (!node->plays || node->ours || node->id == mine) {
    return false;
  }

  const Thing *client = thing(node->owner, CLIENT);

  return client == nullptr || !client->ours;
}

// links every port another application plays through to the port of the
// stream on its side. the left and the right go to their own, what has one
// channel or plays in the middle goes to both.
static void relink(void) {
  uint32_t mine =
    S.sound != nullptr ? pw_stream_get_node_id(S.sound) : SPA_ID_INVALID;

  if (!S.listed || mine == SPA_ID_INVALID) {
    return;
  }

  for (size_t i = 0; i < S.nthings; i++) {
    const Thing *from = &S.things[i];
    const Thing *node =
      from->kind == PORT && from->out && !from->monitor && from->sides
        ? thing(from->owner, NODE)
        : nullptr;

    if (node == nullptr || !foreign(node, mine)) {
      continue;
    }

    for (size_t j = 0; j < S.nthings; j++) {
      const Thing *to = &S.things[j];

      if (to->kind == PORT && !to->out && to->owner == mine &&
          (to->sides & from->sides)) {
        link_ports(from, to);
      }
    }
  }
}

static void on_global(void *, uint32_t id, uint32_t, const char *type, uint32_t,
                      const struct spa_dict *props) {
  Thing t = {.id = id};

  if (props == nullptr) {
    return;
  }

  if (strcmp(type, PW_TYPE_INTERFACE_Client) == 0) {
    const char *pid = spa_dict_lookup(props, PW_KEY_SEC_PID);

    // the echo canceller and the sounds of the app connect by themselves:
    // they are other clients of the same process.
    t.kind = CLIENT;
    t.ours = id == S.client || (pid != nullptr && atoi(pid) == getpid());
  }
  else if (strcmp(type, PW_TYPE_INTERFACE_Node) == 0) {
    const char *class = spa_dict_lookup(props, PW_KEY_MEDIA_CLASS);
    const char *name = spa_dict_lookup(props, PW_KEY_NODE_NAME);
    const char *client = spa_dict_lookup(props, PW_KEY_CLIENT_ID);

    t.kind = NODE;
    t.owner = client != nullptr ? (uint32_t)atoi(client) : SPA_ID_INVALID;
    t.plays = class != nullptr && strcmp(class, "Stream/Output/Audio") == 0;
    t.ours = name != nullptr && strncmp(name, PIPE_OWN, strlen(PIPE_OWN)) == 0;
  }
  else if (strcmp(type, PW_TYPE_INTERFACE_Port) == 0) {
    const char *node = spa_dict_lookup(props, PW_KEY_NODE_ID);
    const char *direction = spa_dict_lookup(props, PW_KEY_PORT_DIRECTION);
    const char *channel = spa_dict_lookup(props, PW_KEY_AUDIO_CHANNEL);
    const char *monitor = spa_dict_lookup(props, PW_KEY_PORT_MONITOR);

    if (node == nullptr || direction == nullptr) {
      return;
    }

    t.kind = PORT;
    t.owner = (uint32_t)atoi(node);
    t.out = strcmp(direction, "out") == 0;
    t.monitor = monitor != nullptr && spa_atob(monitor);

    // a port that names no channel goes to neither side.
    channel = channel != nullptr ? channel : "";

    if (strcmp(channel, "FL") == 0) {
      t.sides = LEFT;
    }
    else if (strcmp(channel, "FR") == 0) {
      t.sides = RIGHT;
    }
    else if (strcmp(channel, "MONO") == 0 || strcmp(channel, "FC") == 0) {
      t.sides = LEFT | RIGHT;
    }
  }
  else {
    return;
  }

  if (S.nthings == S.things_cap) {
    size_t cap = S.things_cap ? S.things_cap * 2 : 64;
    Thing *grown = realloc(S.things, cap * sizeof *grown);

    if (grown == nullptr) {
      return;
    }

    S.things = grown;
    S.things_cap = cap;
  }

  S.things[S.nthings++] = t;
  relink();
}

static void on_global_remove(void *, uint32_t id) {
  for (size_t i = 0; i < S.nthings; i++) {
    if (S.things[i].id == id) {
      S.things[i] = S.things[--S.nthings];
      break;
    }
  }

  for (Link **at = &S.links; *at != nullptr;) {
    Link *l = *at;

    if (l->from == id || l->to == id) {
      *at = l->next;
      unlink_dead(l);
      free(l);
    }
    else {
      at = &l->next;
    }
  }
}

static const struct pw_registry_events registry_events = {
  PW_VERSION_REGISTRY_EVENTS,
  .global = on_global,
  .global_remove = on_global_remove,
};

static void on_shared_done(void *, uint32_t id, int seq) {
  if (id == PW_ID_CORE && seq == S.listing) {
    S.listed = true;
    relink();
  }
}

static const struct pw_core_events shared_events = {
  PW_VERSION_CORE_EVENTS,
  .done = on_shared_done,
};

// on pipewire's audio thread.
static void on_sound(void *) {
  struct pw_buffer *b = pw_stream_dequeue_buffer(S.sound);

  if (b == nullptr) {
    return;
  }

  struct spa_data *d = &b->buffer->datas[0];

  if (d->data != nullptr && d->maxsize > 0) {
    uint32_t offset = d->chunk->offset % d->maxsize;
    uint32_t size = d->chunk->size < d->maxsize - offset ? d->chunk->size
                                                         : d->maxsize - offset;
    size_t frames = size / (2 * sizeof(float));

    if (frames > 0) {
      S.e.sound(S.e.ctx, SPA_PTROFF(d->data, offset, const float), frames);
    }
  }

  pw_stream_queue_buffer(S.sound, b);
}

// its ports come once the session manager shaped it.
static void on_sound_state(void *, enum pw_stream_state,
                           enum pw_stream_state state, const char *error) {
  if (state == PW_STREAM_STATE_ERROR) {
    fprintf(stderr, "quarrel: the sound of the screen failed: %s\n",
            error ? error : "");
  }
  else if (state == PW_STREAM_STATE_PAUSED) {
    relink();
  }
}

static const struct pw_stream_events sound_events = {
  PW_VERSION_STREAM_EVENTS,
  .state_changed = on_sound_state,
  .process = on_sound,
};

// with the lock held. without the flag that has the session manager connect
// it, the stream stays alone: wireplumber still gives such a stream its
// ports, one for each channel, for others to link.
static void listen(void) {
  struct pw_client *client = pw_core_get_client(pipe_core());
  struct pw_properties *props = pw_properties_new(
    PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Capture",
    PW_KEY_NODE_NAME, PIPE_OWN "screen-sound", PW_KEY_NODE_DESCRIPTION,
    "Quarrel screen share", PW_KEY_NODE_AUTOCONNECT, "false", nullptr);

  S.sound = pw_stream_new(pipe_core(), "Quarrel screen share", props);

  if (S.sound == nullptr) {
    return;
  }

  uint8_t buffer[512];
  struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof buffer);
  struct spa_audio_info_raw info = {
    .format = SPA_AUDIO_FORMAT_F32,
    .rate = 48000,
    .channels = 2,
    .position = {SPA_AUDIO_CHANNEL_FL, SPA_AUDIO_CHANNEL_FR},
  };
  const struct spa_pod *params[] = {
    spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &info),
  };

  pw_stream_add_listener(S.sound, &S.sound_listener, &sound_events, nullptr);

  if (pw_stream_connect(S.sound, PW_DIRECTION_INPUT, PW_ID_ANY,
                        PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS,
                        params, 1) < 0) {
    pw_stream_destroy(S.sound);
    S.sound = nullptr;
    return;
  }

  S.client = client != nullptr
               ? pw_proxy_get_bound_id((struct pw_proxy *)client)
               : SPA_ID_INVALID;
  S.registry = pw_core_get_registry(pipe_core(), PW_VERSION_REGISTRY, 0);
  pw_registry_add_listener(S.registry, &S.registry_listener, &registry_events,
                           nullptr);
  pw_core_add_listener(pipe_core(), &S.shared_listener, &shared_events,
                       nullptr);
  S.listing = pw_core_sync(pipe_core(), PW_ID_CORE, 0);
  pipe_hold();
}

// with the lock held.
static void hush(void) {
  if (S.sound == nullptr) {
    return;
  }

  while (S.links != nullptr) {
    Link *l = S.links;

    S.links = l->next;
    unlink_dead(l);
    free(l);
  }

  spa_hook_remove(&S.registry_listener);
  spa_hook_remove(&S.shared_listener);
  pw_proxy_destroy((struct pw_proxy *)S.registry);
  pw_stream_destroy(S.sound);
  free(S.things);
  S.registry = nullptr;
  S.sound = nullptr;
  S.things = nullptr;
  S.nthings = S.things_cap = 0;
  S.listed = false;
  pipe_release();
}

/* ========================================================================== */
/* the pictures.                                                              */
/* ========================================================================== */

static void ended_on_main(void *run);

static void wake_in(uint64_t us) {
  struct timespec after = {(time_t)(us / 1000000), (long)(us % 1000000) * 1000};

  // a timer set to nothing never rings.
  if (us == 0) {
    after.tv_nsec = 1;
  }

  pw_loop_update_timer(pw_thread_loop_get_loop(pipe_loop()), S.timer, &after,
                       nullptr, false);
}

static void send_kept(uint64_t at) {
  uint64_t interval = 1000000 / S.o.fps, slack = interval / 4;
  uint64_t next = S.due + interval, soonest = at + interval - slack;

  // pictures that come a little early or late still go at once, and what
  // comes faster than asked is held to the pace.
  S.due = next > soonest ? next : soonest;
  S.fresh = false;
  S.kept.time = at;
  wake_in(STILL);
  S.e.frame(S.e.ctx, &S.kept);
}

// a picture whose time came, or the last one again while nothing moves.
static void on_timer(void *, uint64_t) {
  if (S.kept.planes[0] != nullptr) {
    send_kept(now());
  }
}

// copies the part of the buffer that holds the picture.
static bool keep(const struct spa_buffer *b) {
  const struct spa_data *d = &b->datas[0];
  const struct spa_meta_header *header =
    spa_buffer_find_meta_data(b, SPA_META_Header, sizeof *header);
  const struct spa_meta_region *crop =
    spa_buffer_find_meta_data(b, SPA_META_VideoCrop, sizeof *crop);
  uint32_t wide = S.format.size.width, tall = S.format.size.height;
  uint32_t x = 0, y = 0;

  // the compositor sends empty buffers for what is no picture, like the
  // pointer moving alone.
  if (b->n_datas == 0 || d->data == nullptr || d->chunk->size == 0 ||
      (d->chunk->flags & SPA_CHUNK_FLAG_CORRUPTED) ||
      (header != nullptr && (header->flags & SPA_META_HEADER_FLAG_CORRUPTED)) ||
      wide == 0 || tall == 0 || d->chunk->offset >= d->maxsize) {
    return false;
  }

  uint32_t stride =
    d->chunk->stride > 0 ? (uint32_t)d->chunk->stride : wide * 4;
  size_t room = d->maxsize - d->chunk->offset;

  if (stride < wide * 4 ||
      (size_t)stride * (tall - 1) + (size_t)wide * 4 > room) {
    return false;
  }

  // a window is a part of a buffer that may be larger than it.
  if (crop != nullptr && spa_meta_region_is_valid(crop) &&
      crop->region.position.x >= 0 && crop->region.position.y >= 0 &&
      (uint64_t)crop->region.position.x + crop->region.size.width <= wide &&
      (uint64_t)crop->region.position.y + crop->region.size.height <= tall) {
    x = (uint32_t)crop->region.position.x;
    y = (uint32_t)crop->region.position.y;
    wide = crop->region.size.width;
    tall = crop->region.size.height;
  }

  size_t need = (size_t)wide * tall * 4;

  if (need > S.cap) {
    uint8_t *grown = realloc(S.pixels, need);

    if (grown == nullptr) {
      return false;
    }

    S.pixels = grown;
    S.cap = need;
  }

  const uint8_t *from =
    SPA_PTROFF(d->data, d->chunk->offset + (size_t)y * stride + (size_t)x * 4,
               const uint8_t);
  bool rgb = S.format.format == SPA_VIDEO_FORMAT_RGBx ||
             S.format.format == SPA_VIDEO_FORMAT_RGBA;

  for (uint32_t row = 0; row < tall; row++) {
    memcpy(S.pixels + (size_t)row * wide * 4, from + (size_t)row * stride,
           (size_t)wide * 4);
  }

  S.kept = (VideoFrame){
    .format = rgb ? FRAME_RGBA : FRAME_BGRA,
    .width = wide,
    .height = tall,
    .planes = {S.pixels},
    .strides = {wide * 4},
  };
  return true;
}

static void on_process(void *) {
  struct pw_buffer *b, *last = nullptr;

  // the newest picture is the one kept, the older ones go back at once.
  while ((b = pw_stream_dequeue_buffer(S.stream)) != nullptr) {
    if (last != nullptr) {
      pw_stream_queue_buffer(S.stream, last);
    }

    last = b;
  }

  if (last == nullptr) {
    return;
  }

  bool kept = keep(last->buffer);

  pw_stream_queue_buffer(S.stream, last);

  if (!kept) {
    return;
  }

  uint64_t at = now(), slack = 1000000 / S.o.fps / 4;

  S.fresh = true;

  if (at + slack >= S.due) {
    send_kept(at);
  }
  else {
    wake_in(S.due - at);
  }
}

static void on_param(void *, uint32_t id, const struct spa_pod *param) {
  if (param == nullptr || id != SPA_PARAM_Format ||
      spa_format_video_raw_parse(param, &S.format) < 0) {
    return;
  }

  // buffers the cpu reads rather than the gpu's, and where the picture is
  // in them.
  uint8_t buffer[512];
  struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof buffer);
  const struct spa_pod *params[] = {
    spa_pod_builder_add_object(
      &b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
      SPA_PARAM_BUFFERS_dataType,
      SPA_POD_CHOICE_FLAGS_Int((1 << SPA_DATA_MemPtr) | (1 << SPA_DATA_MemFd))),
    spa_pod_builder_add_object(
      &b, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta, SPA_PARAM_META_type,
      SPA_POD_Id(SPA_META_VideoCrop), SPA_PARAM_META_size,
      SPA_POD_Int(sizeof(struct spa_meta_region))),
    spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
                               SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Header),
                               SPA_PARAM_META_size,
                               SPA_POD_Int(sizeof(struct spa_meta_header))),
  };

  pw_stream_update_params(S.stream, params, 3);
}

static void on_state(void *run, enum pw_stream_state,
                     enum pw_stream_state state, const char *error) {
  if (state == PW_STREAM_STATE_ERROR) {
    fprintf(stderr, "quarrel: the screen failed: %s\n", error ? error : "");
    platform_post(ended_on_main, run);
  }
}

static const struct pw_stream_events stream_events = {
  PW_VERSION_STREAM_EVENTS,
  .state_changed = on_state,
  .param_changed = on_param,
  .process = on_process,
};

// the portal closed its end.
static void on_core_error(void *run, uint32_t id, int, int res, const char *) {
  if (id == PW_ID_CORE && res == -EPIPE) {
    platform_post(ended_on_main, run);
  }
}

static const struct pw_core_events core_events = {
  PW_VERSION_CORE_EVENTS,
  .error = on_core_error,
};

// with the lock held.
static void close_capture(void) {
  hush();

  if (S.timer != nullptr) {
    pw_loop_destroy_source(pw_thread_loop_get_loop(pipe_loop()), S.timer);
    S.timer = nullptr;
  }

  if (S.stream != nullptr) {
    pw_stream_destroy(S.stream);
    S.stream = nullptr;
  }

  if (S.core != nullptr) {
    spa_hook_remove(&S.core_listener);
    pw_core_disconnect(S.core);
    S.core = nullptr;
  }

  free(S.pixels);
  S.pixels = nullptr;
  S.cap = 0;
  S.kept = (VideoFrame){};
  S.fresh = false;
  S.due = 0;
}

// reads the node the portal gave over the connection it opened, which
// becomes pipewire's to close.
static bool capture(int fd) {
  // the sound needs the connection everything shares, the pictures only
  // its loop.
  bool sound = pipe_start() && S.o.sound && S.e.sound != nullptr;

  if (pipe_loop() == nullptr || pipe_context() == nullptr) {
    close(fd);
    return false;
  }

  pipe_lock();

  defer pipe_unlock();

  S.core = pw_context_connect_fd(pipe_context(), fd, nullptr, 0);

  if (S.core == nullptr) {
    return false;
  }

  pw_core_add_listener(S.core, &S.core_listener, &core_events, run_of());
  S.stream = pw_stream_new(
    S.core, "Quarrel screen share",
    pw_properties_new(PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY,
                      "Capture", PW_KEY_MEDIA_ROLE, "Screen", PW_KEY_NODE_NAME,
                      "quarrel-screen", nullptr));
  S.timer =
    pw_loop_add_timer(pw_thread_loop_get_loop(pipe_loop()), on_timer, nullptr);

  if (S.stream == nullptr || S.timer == nullptr) {
    close_capture();
    return false;
  }

  // the compositor is asked for no more pictures than wanted: it says 0 for
  // a rate that varies, and holds to the most it is given.
  uint8_t buffer[1024];
  struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof buffer);
  struct spa_fraction most = SPA_FRACTION(S.o.fps, 1);
  const struct spa_pod *params[] = {
    spa_pod_builder_add_object(
      &b, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat, SPA_FORMAT_mediaType,
      SPA_POD_Id(SPA_MEDIA_TYPE_video), SPA_FORMAT_mediaSubtype,
      SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw), SPA_FORMAT_VIDEO_format,
      SPA_POD_CHOICE_ENUM_Id(5, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRx,
                             SPA_VIDEO_FORMAT_BGRA, SPA_VIDEO_FORMAT_RGBx,
                             SPA_VIDEO_FORMAT_RGBA),
      SPA_FORMAT_VIDEO_size,
      SPA_POD_CHOICE_RANGE_Rectangle(&SPA_RECTANGLE(1920, 1080),
                                     &SPA_RECTANGLE(1, 1),
                                     &SPA_RECTANGLE(16384, 16384)),
      SPA_FORMAT_VIDEO_framerate,
      SPA_POD_CHOICE_RANGE_Fraction(&most, &SPA_FRACTION(0, 1), &most),
      SPA_FORMAT_VIDEO_maxFramerate,
      SPA_POD_CHOICE_RANGE_Fraction(&most, &SPA_FRACTION(1, 1), &most)),
  };

  pw_stream_add_listener(S.stream, &S.stream_listener, &stream_events,
                         run_of());

  if (pw_stream_connect(S.stream, PW_DIRECTION_INPUT, S.node,
                        PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS,
                        params, 1) < 0) {
    close_capture();
    return false;
  }

  if (sound) {
    listen();
  }

  return true;
}

/* ========================================================================== */
/* the portal. each of its steps answers twice: the call with the name of a   */
/* request, then the request with a signal that says how it went, the picker  */
/* being the last one's.                                                      */
/* ========================================================================== */

static void forget_request(void) {
  if (S.on_response != 0) {
    g_dbus_connection_signal_unsubscribe(S.bus, S.on_response);
    S.on_response = 0;
  }

  g_clear_pointer(&S.request, g_free);
  S.then = nullptr;
}

// ends everything of the share, the picker too, and tells no one.
static void close_share(void) {
  S.run++;
  S.phase = IDLE;

  if (S.cancel != nullptr) {
    g_cancellable_cancel(S.cancel);
    g_clear_object(&S.cancel);
  }

  if (S.on_closed != 0) {
    g_dbus_connection_signal_unsubscribe(S.bus, S.on_closed);
    S.on_closed = 0;
  }

  // a request still waited for is the picker or what comes before it.
  if (S.request != nullptr) {
    g_dbus_connection_call(S.bus, PORTAL, S.request,
                           "org.freedesktop.portal.Request", "Close", nullptr,
                           nullptr, G_DBUS_CALL_FLAGS_NO_AUTO_START, -1,
                           nullptr, nullptr, nullptr);
  }

  if (S.session != nullptr) {
    g_dbus_connection_call(S.bus, PORTAL, S.session,
                           "org.freedesktop.portal.Session", "Close", nullptr,
                           nullptr, G_DBUS_CALL_FLAGS_NO_AUTO_START, -1,
                           nullptr, nullptr, nullptr);
  }

  forget_request();
  g_clear_pointer(&S.session, g_free);

  if (pipe_loop() != nullptr) {
    pipe_lock();
    close_capture();
    pipe_unlock();
  }
}

static void fail(void) {
  ScreenEvents e = S.e;

  close_share();
  e.picked(e.ctx, false);
}

static void ended_on_main(void *run) {
  if (stale(run) || S.phase != SHARING) {
    return;
  }

  ScreenEvents e = S.e;

  close_share();

  if (e.ended != nullptr) {
    e.ended(e.ctx);
  }
}

// the user stopped the share from the desktop's own controls, or what was
// shared is gone.
static void on_closed(GDBusConnection *, const char *, const char *,
                      const char *, const char *, GVariant *, void *run) {
  if (stale(run)) {
    return;
  }

  if (S.phase == SHARING) {
    ended_on_main(run);
  }
  else {
    fail();
  }
}

static void on_response(GDBusConnection *, const char *, const char *,
                        const char *, const char *, GVariant *args, void *run) {
  uint32_t code = 2;
  GVariant *results = nullptr;
  void (*then)(GVariant *results) = S.then;

  if (stale(run) || then == nullptr) {
    return;
  }

  if (g_variant_is_of_type(args, G_VARIANT_TYPE("(ua{sv})"))) {
    g_variant_get(args, "(u@a{sv})", &code, &results);
  }

  forget_request();

  // 1 when the user closed the picker, 2 when the portal gave up.
  if (code != 0 || results == nullptr) {
    fail();
  }
  else {
    then(results);
  }

  g_clear_pointer(&results, g_variant_unref);
}

// the unique name of this connection as the portal writes it in paths.
static char *sender(void) {
  char *name = g_strdup(g_dbus_connection_get_unique_name(S.bus) + 1);

  for (char *c = name; *c != '\0'; c++) {
    if (*c == '.') {
      *c = '_';
    }
  }

  return name;
}

// the request of the next call is named after `token`, and listened to
// before the call is made: its answer may come before the call's own.
static void expect(char token[static 32], void (*then)(GVariant *results)) {
  char *from = sender();

  snprintf(token, 32, "quarrel%u", g_random_int());
  S.request = g_strdup_printf(OBJECT "/request/%s/%s", from, token);
  S.then = then;
  S.on_response = g_dbus_connection_signal_subscribe(
    S.bus, PORTAL, "org.freedesktop.portal.Request", "Response", S.request,
    nullptr, G_DBUS_SIGNAL_FLAGS_NONE, on_response, run_of(), nullptr);
  g_free(from);
}

static void on_called(GObject *, GAsyncResult *result, void *run) {
  GVariant *answer = g_dbus_connection_call_finish(S.bus, result, nullptr);

  if (answer != nullptr) {
    g_variant_unref(answer);
  }
  else if (!stale(run)) {
    fail();
  }
}

static void call(const char *method, GVariant *args) {
  g_dbus_connection_call(S.bus, PORTAL, OBJECT, CAST, method, args,
                         G_VARIANT_TYPE("(o)"), G_DBUS_CALL_FLAGS_NONE, -1,
                         S.cancel, on_called, run_of());
}

static void on_remote(GObject *, GAsyncResult *result, void *run) {
  GUnixFDList *fds = nullptr;
  GVariant *answer = g_dbus_connection_call_with_unix_fd_list_finish(
    S.bus, &fds, result, nullptr);
  int fd = -1;

  if (answer != nullptr && fds != nullptr) {
    gint32 index = 0;

    g_variant_get(answer, "(h)", &index);
    fd = g_unix_fd_list_get(fds, index, nullptr);
  }

  g_clear_pointer(&answer, g_variant_unref);
  g_clear_object(&fds);

  if (stale(run)) {
    if (fd >= 0) {
      close(fd);
    }

    return;
  }

  if (fd < 0 || !capture(fd)) {
    fail();
    return;
  }

  S.phase = SHARING;
  S.e.picked(S.e.ctx, true);
}

// the user picked: what they picked is a node of pipewire, reached over a
// connection the portal opens.
static void on_started(GVariant *results) {
  GVariant *streams =
    g_variant_lookup_value(results, "streams", G_VARIANT_TYPE("a(ua{sv})"));
  GVariantBuilder o;

  if (streams == nullptr || g_variant_n_children(streams) == 0) {
    g_clear_pointer(&streams, g_variant_unref);
    fail();
    return;
  }

  g_variant_get_child(streams, 0, "(u@a{sv})", &S.node, nullptr);
  g_variant_unref(streams);

  g_variant_builder_init(&o, G_VARIANT_TYPE_VARDICT);
  g_dbus_connection_call_with_unix_fd_list(
    S.bus, PORTAL, OBJECT, CAST, "OpenPipeWireRemote",
    g_variant_new("(oa{sv})", S.session, &o), G_VARIANT_TYPE("(h)"),
    G_DBUS_CALL_FLAGS_NONE, -1, nullptr, S.cancel, on_remote, run_of());
}

static void on_selected(GVariant *) {
  char token[32];
  GVariantBuilder o;

  expect(token, on_started);
  g_variant_builder_init(&o, G_VARIANT_TYPE_VARDICT);
  g_variant_builder_add(&o, "{sv}", "handle_token",
                        g_variant_new_string(token));
  // the picker has no window of the app to stay above.
  call("Start", g_variant_new("(osa{sv})", S.session, "", &o));
}

static void on_session(GVariant *results) {
  const char *session = nullptr;
  char token[32];
  GVariantBuilder o;

  if (g_variant_lookup(results, "session_handle", "&s", &session) &&
      strcmp(session, S.session) != 0) {
    g_free(S.session);
    S.session = g_strdup(session);
  }

  S.on_closed = g_dbus_connection_signal_subscribe(
    S.bus, PORTAL, "org.freedesktop.portal.Session", "Closed", S.session,
    nullptr, G_DBUS_SIGNAL_FLAGS_NONE, on_closed, run_of(), nullptr);

  expect(token, on_selected);
  g_variant_builder_init(&o, G_VARIANT_TYPE_VARDICT);
  g_variant_builder_add(&o, "{sv}", "handle_token",
                        g_variant_new_string(token));
  g_variant_builder_add(
    &o, "{sv}", "types",
    g_variant_new_uint32(S.kinds & (KIND_MONITOR | KIND_WINDOW)));
  g_variant_builder_add(&o, "{sv}", "multiple", g_variant_new_boolean(false));

  // the pointer drawn in the pictures, which the first portals could not.
  if (S.version >= 2 && (S.cursors & CURSOR_EMBEDDED)) {
    g_variant_builder_add(&o, "{sv}", "cursor_mode",
                          g_variant_new_uint32(CURSOR_EMBEDDED));
  }

  call("SelectSources", g_variant_new("(oa{sv})", S.session, &o));
}

// what the portal can share, which also tells whether there is one.
static void on_properties(GObject *, GAsyncResult *result, void *run) {
  GVariant *answer = g_dbus_connection_call_finish(S.bus, result, nullptr);
  GVariant *props = nullptr;

  if (stale(run)) {
    g_clear_pointer(&answer, g_variant_unref);
    return;
  }

  if (answer != nullptr) {
    g_variant_get(answer, "(@a{sv})", &props);
    g_variant_lookup(props, "AvailableSourceTypes", "u", &S.kinds);
    g_variant_lookup(props, "AvailableCursorModes", "u", &S.cursors);
    g_variant_lookup(props, "version", "u", &S.version);
    g_variant_unref(props);
    g_variant_unref(answer);
  }

  if (!(S.kinds & (KIND_MONITOR | KIND_WINDOW))) {
    fail();
    return;
  }

  // the session is named by the app too, so that it can be closed before
  // the portal said it made it.
  char token[32], name[32];
  char *from = sender();
  GVariantBuilder o;

  snprintf(name, sizeof name, "quarrel%u", g_random_int());
  S.session = g_strdup_printf(OBJECT "/session/%s/%s", from, name);
  g_free(from);

  expect(token, on_session);
  g_variant_builder_init(&o, G_VARIANT_TYPE_VARDICT);
  g_variant_builder_add(&o, "{sv}", "handle_token",
                        g_variant_new_string(token));
  g_variant_builder_add(&o, "{sv}", "session_handle_token",
                        g_variant_new_string(name));
  call("CreateSession", g_variant_new("(a{sv})", &o));
}

bool screen_share(const ScreenOptions *o, const ScreenEvents *e) {
  if (S.phase != IDLE) {
    return false;
  }

  if (S.bus == nullptr) {
    S.bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
  }

  if (S.bus == nullptr) {
    return false;
  }

  S.o = *o;
  S.o.fps = o->fps > 0 ? o->fps : 30;
  S.e = *e;
  S.phase = ASKING;
  S.run++;
  S.cancel = g_cancellable_new();
  S.kinds = S.cursors = S.version = 0;

  g_dbus_connection_call(
    S.bus, PORTAL, OBJECT, "org.freedesktop.DBus.Properties", "GetAll",
    g_variant_new("(s)", CAST), G_VARIANT_TYPE("(a{sv})"),
    G_DBUS_CALL_FLAGS_NONE, -1, S.cancel, on_properties, run_of());
  return true;
}

void screen_stop(void) {
  if (S.phase != IDLE) {
    close_share();
  }
}

bool screen_sharing(void) {
  return S.phase != IDLE;
}

// the portal names neither the screen nor the window it shares.
const char *screen_name(void) {
  return "";
}

bool screen_has_sound(void) {
  return pipe_start();
}

// what there is to share is only shown by the portal's picker, and a share
// keeps how it started.
bool screen_lists(void) {
  return false;
}

void screen_look(const ScreenLooks *) {
}

void screen_unlook(void) {
}

void screen_allow(void) {
}

bool screen_adjusts(void) {
  return false;
}

void screen_adjust(const ScreenOptions *) {
}
