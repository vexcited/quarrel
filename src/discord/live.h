#ifndef QUARREL_DISCORD_LIVE_H
#define QUARREL_DISCORD_LIVE_H

#include "discord/session.h"
#include "voice/screen.h"
#include "voice/voice.h"

/* ========================================================================== */
/* the screens shared in the call the account is in, which discord calls      */
/* streams: the one it shares itself, and the ones of the others it watches.  */
/* each goes through a connection of its own beside the call's, which the     */
/* gateway opens when asked.                                                  */
/*                                                                            */
/*   session_share(session, &options);  what was chosen, or the system asks   */
/*   session_watch(session, user_id);   someone else's                        */
/*   const LiveStream *l = session_stream(session, user_id);                  */
/*   ... voice_picture(l->voice, user_id, &width, &height) is drawn ...       */
/*                                                                            */
/* everything is called from the main thread.                                 */
/* ========================================================================== */

typedef struct {
  // who shares.
  Snowflake user_id;
  // the stream's connection, see voice_status for how it goes and
  // voice_picture for what it shows. never null.
  Voice *voice;
  // whoever shares stopped for a moment: their window is hidden.
  bool paused;
  // how many watch, as discord last said.
  size_t viewers;
} LiveStream;

// shares a screen or a window in the call, with what it plays when
// `o->sound`: what `o` chose, or what the system's own picker then asks for.
// false when the account is in no connected call, or something is being
// shared already.
bool session_share(Session *s, const ScreenOptions *o);
// the share under way goes on as `o` says, where screen_adjusts. what is
// shared stays.
void session_share_adjust(Session *s, const ScreenOptions *o);
void session_share_stop(Session *s);
// from session_share until the share is over, by whoever's doing.
[[gnu::pure]] bool session_sharing(const Session *s);

// watches the screen `user_id` shares in the account's call.
void session_watch(Session *s, Snowflake user_id);
void session_unwatch(Session *s, Snowflake user_id);
// the stream of `user_id` the account watches, or shares for its own id.
// null for none.
[[gnu::pure]] const LiveStream *session_stream(const Session *s,
                                               Snowflake user_id);
// why the last stream that discord refused or ended was, null when none
// was since the last share or watch.
[[gnu::pure]] const char *session_stream_error(const Session *s);

/* ========================================================================== */
/* for session.c.                                                             */
/* ========================================================================== */

void live_dispatch(Session *s, const char *type, const cima_json *data);
// the call is over, and every stream with it.
void live_reset(Session *s);
void live_free(Session *s);

#endif
