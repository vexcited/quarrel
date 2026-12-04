#include "components.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <civue/dsl.h>

#include "discord/markdown.h"
#include "widgets.h"

#define CALL_CHAT_KEY "call_chat_width"
#define CALL_HEIGHT_KEY "call_height"

// the client's own measures: the chat beside a call is at least 450 points
// wide and leaves the call 550, and a call over its chat is 240 points high
// while nobody films, then no less than 230.
constexpr float CALL_CHAT_MIN = 450;
constexpr float CALL_ROOM_MIN = 550;
constexpr float CALL_BAND = 240;
constexpr float CALL_HEIGHT_MIN = 230;
// what a call dragged down leaves of the chat under it.
constexpr float CALL_CHAT_ROOM = 160;
constexpr float CALL_RADIUS = 8;

static bool has_member_list(const Channel *c) {
  return c->guild_id || c->type == CHANNEL_GROUP_DM;
}

// the way back to the forum of a post, before its title.
static void forum_crumb(App *app, const Channel *forum) {
  const Look *k = &app->look;

  div(key(id("forum-crumb")), flex, items_center, gap(2), flex_shrink_0,
      min_w(0), max_w(px(240)), text_color(k->subtle),
      hover(text_color(k->strong)), cursor_pointer) {
    if (button().activated) {
      app_select_channel(app, forum->id);
    }

    if (forum->type == CHANNEL_GUILD_MEDIA) {
      icon(mingcute, pic_fill, size(5), flex_shrink_0, text_color(k->faint));
    }
    else {
      icon(mingcute, messages_square_fill, size(5), flex_shrink_0,
           text_color(k->faint));
    }

    text(forum->name ? forum->name : "", min_w(0), truncate,
         font_weight(semibold));
  }

  icon(mingcute, right_fill, size(4), flex_shrink_0, text_color(k->faint));
}

static void follow_button(App *app, const Channel *c) {
  const Look *k = &app->look;
  bool joined = c->thread_joined;

  div(key(id("follow-post")), flex, items_center, gap(1), flex_shrink_0, h(8),
      px(3), rounded(lg), border(1),
      border_color(joined ? k->border_strong : CIVUE_CLEAR),
      style(.bg = joined ? CIVUE_CLEAR : k->primary),
      hover(bg(joined ? k->hover : k->primary_hover)), text_size(px(14)),
      line_height(px(18)), font_weight(semibold),
      text_color(joined ? k->text : k->on_primary), cursor_pointer) {
    if (button().activated) {
      session_follow(app->session, c->id, !joined);
    }

    if (joined) {
      icon(mingcute, notification_fill, size(4));
    }
    else {
      icon(mingcute, bell_plus_fill, size(4));
    }

    text(joined ? "Following" : "Follow");
    hint(app, id("follow-post"), &(civue_response){.rect = here()},
         "Add this post to your channel list and receive notifications about "
         "it.",
         CIVUE_TOOLTIP_BELOW);
  }
}

void chat_header(App *app, Channel *c, bool over_call) {
  const Look *k = &app->look;
  Store *store = app->session->store;
  const Channel *forum =
    store_is_post(store, c) ? store_channel(store, c->parent_id) : nullptr;
  char name[128];

  store_channel_name(store, c, name, sizeof name);

  div(flex, items_center, gap(2), flex_shrink_0, h(px(HEADER_HEIGHT)), px(4),
      border_b(over_call ? 0 : 1), border_color(k->border)) {
    window_handle(id("chat-header"));

    if (forum) {
      forum_crumb(app, forum);
    }
    else if (c->type == CHANNEL_DM) {
      const User *user =
        c->nrecipients ? store_user(store, c->recipients[0]) : nullptr;

      avatar(app, user, 0, 24, true, k->chat);
    }
    else if (c->type == CHANNEL_GROUP_DM) {
      icon(mingcute, group_fill, size(5), flex_shrink_0, text_color(k->faint));
    }
    else if (channel_is_voice(c)) {
      icon(mingcute, volume_fill, size(5), flex_shrink_0, text_color(k->faint));
    }
    else if (channel_is_thread(c)) {
      icon(mingcute, message_2_fill, size(5), flex_shrink_0,
           text_color(k->faint));
    }
    else {
      icon(mingcute, hashtag_fill, size(5), flex_shrink_0, text_color(k->faint));
    }

    text(name, flex_shrink_0, max_w(1_2), truncate, font_weight(semibold),
         text_color(k->strong));

    if (forum) {
      civue_rect anchor = {};

      div(flex_1) {}
      follow_button(app, c);

      div(flex_shrink_0) {
        anchor = here();

        if (icon_button(app, id("post-more"), CIVUE_ICON(mingcute, more_1_fill), 32,
                        20, "More")) {
          app_toggle(app, POPOVER_POST_MENU);
        }
      }

      post_menu(app, c, anchor);
    }
    else if (c->topic && *c->topic) {
      MdDoc *doc =
        md_parse(c->topic, strlen(c->topic), &(MdOptions){.inline_only = true});
      char *plain = md_plain_text(doc);

      div(w(px), h(6), mx(2), flex_shrink_0, bg(k->border_strong)) {}
      text(plain ? plain : "", flex_1, min_w(0), truncate, text_size(px(14)),
           text_color(k->subtle));

      free(plain);
      md_free(doc);
    }
    else {
      div(flex_1) {}
    }

    // a private channel is called from here, the call then shows over its
    // messages with the rest of its buttons.
    if (channel_is_private(c) && app->session->voice_channel_id != c->id) {
      bool going = store_call(store, c->id) != nullptr;

      if (icon_button(app, id("call-start"),
                      going ? CIVUE_ICON(mingcute, phone_incoming_fill)
                            : CIVUE_ICON(mingcute, phone_fill),
                      32, 20, going ? "Join Call" : "Start Voice Call")) {
        voice_join(app, c->id);
      }
    }

    // the chat of a voice channel opens beside its call.
    if (channel_is_voice(c) &&
        icon_button(app, id("call-toggle"), CIVUE_ICON(ph, chat_circle_fill),
                    32, 20, app->voice_chat ? "Hide Chat" : "Show Chat")) {
      app->voice_chat = !app->voice_chat;
    }

    if (has_member_list(c) && !channel_is_voice(c) &&
        icon_button(
          app, id("members-toggle"), CIVUE_ICON(mingcute, group_fill), 32, 20,
          app->members_hidden ? "Show Member List" : "Hide Member List")) {
      app->members_hidden = !app->members_hidden;
    }

    header_end(app);
  }
}

// the messages of the channel and what writes to it, down the open node.
static void conversation(App *app, Channel *c) {
  message_list(app, c);
  composer(app, c);
  message_popovers(app, c);
  component_select(app, c);
  gif_picker(app, c);
  sticker_picker(app, c);
  sticker_info(app, c);
  emoji_picker(app, c);
  emoji_info_card(app, c);
}

// the chat of a voice channel beside its call, as the client's sidebar:
// what it is of, the way to close it, then the messages.
static void chat_sidebar(App *app, Channel *c, float width) {
  const Look *k = &app->look;
  char name[128];

  store_channel_name(app->session->store, c, name, sizeof name);

  div(key(id("call-chat")), flex, flex_col, flex_shrink_0, w(px(width)),
      h(full), min_w(0), rounded_tl(px(CALL_RADIUS)), bg(k->chat), border_l(1),
      border_color(k->frame_border), overflow_hidden) {
    div(flex, items_center, gap(2), flex_shrink_0, h(px(HEADER_HEIGHT)), px(4),
        border_b(1), border_color(k->border)) {
      icon(ph, chat_circle_fill, size(5), flex_shrink_0, text_color(k->faint));
      text(name, flex_1, min_w(0), truncate, font_weight(semibold),
           text_color(k->strong));

      if (icon_button(app, id("call-chat-close"),
                      CIVUE_ICON(mingcute, close_fill), 32, 20, "Close")) {
        app->voice_chat = false;
      }

      // room for the window's buttons where they cut into it.
      float room = (float)(here().x1 - app->notch.x0);

      if (app->notch.y1 > here().y0 && room > 0) {
        div(flex_shrink_0, w(px(room))) {}
      }
    }

    conversation(app, c);
  }
}

// the client's own bounds of the chat beside a call in `page`: no narrower
// than CALL_CHAT_MIN, and CALL_ROOM_MIN left to the call.
static void chat_sidebar_bounds(civue_rect page, float *least, float *most) {
  float room = (float)civue_rect_w(page);

  *most = fmaxf(room - CALL_ROOM_MIN, fminf(CALL_CHAT_MIN, room / 2));
  *least = fminf(CALL_CHAT_MIN, *most);
}

// how wide the chat beside a call is, as the user last made it.
static float chat_sidebar_width(App *app, civue_rect page) {
  float least, most;

  if (app->call_chat_width == 0) {
    char *saved = platform_pref_get(CALL_CHAT_KEY);

    app->call_chat_width = saved ? strtof(saved, nullptr) : 0;
    free(saved);

    if (app->call_chat_width < CALL_CHAT_MIN) {
      app->call_chat_width = CALL_CHAT_MIN;
    }
  }

  chat_sidebar_bounds(page, &least, &most);

  return fminf(fmaxf(app->call_chat_width, least), most);
}

// the edge between a call and the chat beside it is dragged to size the
// chat, which is kept once it is let go. after both are drawn, to be over
// them.
static void chat_sidebar_grip(App *app, civue_rect page, float width) {
  civue_ui *ui = civue_ui_current();
  civue_response grip = civue_interact(
    ui, id("call-chat-handle"),
    civue_rect_from(page.x1 - width - 4, page.y0, page.x1 - width + 4,
                    page.y1),
    CIVUE_SENSE_DRAG);
  float least, most;

  chat_sidebar_bounds(page, &least, &most);

  if (grip.hovered || grip.dragging) {
    civue_set_cursor(ui, CIVUE_CURSOR_RESIZE_H);
  }

  if (grip.dragging && ui->input.has_mouse) {
    width = fminf(fmaxf((float)page.x1 - ui->input.mouse.x, least), most);

    if (width != app->call_chat_width) {
      app->call_chat_width = width;
      civue_window_wake();
    }
  }

  if (grip.released) {
    char digits[16];

    snprintf(digits, sizeof digits, "%d", (int)app->call_chat_width);
    platform_pref_set(CALL_CHAT_KEY, digits);
  }
}

// how tall the call of a private channel is over its chat: a band for one
// nobody films in, else half the page or what the user made it.
static float private_call_height(App *app, CallLayout layout,
                                 civue_rect page) {
  float room = (float)civue_rect_h(page);
  float most = fmaxf(room - CALL_CHAT_ROOM, CALL_HEIGHT_MIN);

  if (layout == CALL_NO_CHAT) {
    return room;
  }

  if (layout == CALL_MINIMUM) {
    return fminf(CALL_BAND, room);
  }

  if (app->call_height == 0) {
    char *saved = platform_pref_get(CALL_HEIGHT_KEY);

    app->call_height = saved ? strtof(saved, nullptr) : -1;
    free(saved);

    if (app->call_height < CALL_HEIGHT_MIN) {
      app->call_height = -1;
    }
  }

  float height = app->call_height > 0 ? app->call_height : floorf(room / 2);

  return fminf(fmaxf(height, CALL_HEIGHT_MIN), most);
}

// the foot of a call over its chat is dragged to size it, which is kept
// once it is let go. after both are drawn, to be over them.
static void private_call_grip(App *app, civue_rect page, float height) {
  civue_ui *ui = civue_ui_current();
  float most = fmaxf((float)civue_rect_h(page) - CALL_CHAT_ROOM,
                     CALL_HEIGHT_MIN);
  civue_response grip = civue_interact(
    ui, id("call-height-handle"),
    civue_rect_from(page.x0, page.y0 + height - 2, page.x1,
                    page.y0 + height + 2),
    CIVUE_SENSE_DRAG);

  if (grip.hovered || grip.dragging) {
    civue_set_cursor(ui, CIVUE_CURSOR_RESIZE_V);
  }

  if (grip.dragging && ui->input.has_mouse) {
    height = fminf(
      fmaxf(ui->input.mouse.y - (float)page.y0, CALL_HEIGHT_MIN), most);

    if (height != app->call_height) {
      app->call_height = height;
      civue_window_wake();
    }
  }

  if (grip.released && app->call_height > 0) {
    char digits[16];

    snprintf(digits, sizeof digits, "%d", (int)app->call_height);
    platform_pref_set(CALL_HEIGHT_KEY, digits);
  }
}

void chat(App *app, Channel *c) {
  const Look *k = &app->look;
  civue_ui *ui = civue_ui_current();
  const Session *s = app->session;
  bool voice = channel_is_voice(c);
  // the call of a private channel shows over its messages, as the client
  // has it.
  bool calling =
    channel_is_private(c) &&
    (s->voice_channel_id == c->id || store_call(s->store, c->id) != nullptr);
  bool staged = voice || calling;
  CallLayout layout = staged ? call_layout(app, c) : CALL_NO_CHAT;
  bool beside = voice && app->voice_chat;
  bool under = !staged || (calling && layout != CALL_NO_CHAT);
  bool members = has_member_list(c) && !voice && !app->members_hidden;
  bool full = staged && app->call_full == c->id;

  // the call over the whole window, its chat left behind.
  if (full) {
    app->covers_buttons = true;

    overlay() {
      div(key(id("call-full")), left(0), top(0), w(px(ui->size.x)),
          h(px(ui->size.y)), flex, flex_col, bg(CIVUE_BLACK),
          text_color(k->text), text_size(px(16)), line_height(px(22))) {
        // a press on the call is not one on what is behind it.
        button();
        voice_stage(app, c, CALL_NO_CHAT);
      }
    }
  }

  div(key(id("chat-page")), flex, flex_col, flex_1, min_w(0), h(full)) {
    civue_rect page = here();
    float height = 0, width = 0;

    if (!staged) {
      chat_header(app, c, false);
    }
    else if (!full) {
      height = private_call_height(app, voice ? CALL_NO_CHAT : layout, page);
      width = beside ? chat_sidebar_width(app, page) : 0;

      // a layout taken or left slides, a drag follows the pointer.
      float shown = civue_owns_pointer(ui, id("call-height-handle")) ||
                        ui->reduce_motion
                      ? height
                      : civue_animate(ui, id("call-height"), height, .35f);

      div(key(id("call-wrapper")), flex, flex_shrink_0, min_w(0),
          h(px(under ? shown : height)), bg(k->frame)) {
        div(key(id("call-container")), flex, flex_col, flex_1, min_w(0),
            h(full), rounded_r(px(beside ? CALL_RADIUS : 0)),
            bg(layout == CALL_MINIMUM ? k->surface_high : CIVUE_BLACK),
            overflow_hidden) {
          voice_stage(app, c, layout);
        }

        if (beside) {
          chat_sidebar(app, c, width);
        }
      }
    }

    if (under) {
      div(flex, flex_1, min_h(0)) {
        div(flex, flex_col, flex_1, min_w(0), h(full)) {
          conversation(app, c);
        }

        if (members) {
          member_list(app, c);
        }
      }
    }

    if (staged && !full && beside) {
      chat_sidebar_grip(app, page, width);
    }

    if (staged && !full && calling && layout == CALL_NORMAL) {
      private_call_grip(app, page, height);
    }
  }
}
