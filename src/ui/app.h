#ifndef QUARREL_UI_APP_H
#define QUARREL_UI_APP_H

#include <civue/civue.h>
#include <hcaptcha/hcaptcha.h>

#include "discord/session.h"
#include "images.h"
#include "look.h"
#include "platform/platform.h"
#include "voice/audio.h"

// discord's hcaptcha challenge, and how the last frame left it: an open one
// is shown over the whole window.
typedef struct {
  hcaptcha *h;
  hcaptcha_status was;
} Captcha;

constexpr float TOP_BAR_HEIGHT = 38;
// the rail of servers, then the card of what is open, as wide as the user
// made it with the room around it. on macos the window's buttons sit over
// the rail, which is as wide as them with their margin on both sides and
// starts under them. the card beside it goes up to the window's top.
#ifdef __APPLE__
constexpr float RAIL_WIDTH = 84;
constexpr float RAIL_TOP = TOP_BAR_HEIGHT;
#else
constexpr float RAIL_WIDTH = 72;
constexpr float RAIL_TOP = 4;
#endif
constexpr float SIDEBAR_WIDTH = 268;
constexpr float SIDEBAR_MIN = 216;
constexpr float SIDEBAR_MAX = 428;
// windows 11 rounds its windows by 8 points, and the panels' corners follow
// them there.
#ifdef _WIN32
constexpr float PANEL_RADIUS = 8;
#else
constexpr float PANEL_RADIUS = 12;
#endif
constexpr float MEMBER_LIST_WIDTH = 264;
constexpr float HEADER_HEIGHT = 48;
// where what a message says starts, its avatar before it.
constexpr float MESSAGE_GUTTER = 72;
// the room a list of messages leaves under its last one, where the composer
// says who types.
constexpr float MESSAGE_FOOT = 24;
// the channel a guild was last left on.
typedef struct {
  Snowflake guild_id, channel_id;
} LastChannel;

typedef enum : uint8_t {
  FRIENDS_ONLINE,
  FRIENDS_ALL,
  FRIENDS_IMPLICIT,
  FRIENDS_ADD,
} FriendsTab;

typedef CIVUE_VEC(Snowflake) Ids;

// a byte of what the words of a message read as once drawn, mentions by
// their names and custom emoji by theirs between colons.
typedef struct {
  Snowflake message;
  uint32_t at;
} TextPlace;

// a media a menu offers to copy or save: its file, what the media proxy
// serves of it, and its name, all owned. none while `url` is null. a video
// is saved, never copied.
typedef struct {
  char *url, *proxy_url, *filename;
  bool video;
} ImageRef;

// what the words nearest to the pointer say of it in a frame: the place
// under it and the bytes of the selection's unit there, a word or a
// paragraph being taken whole. `pressed` when the press went down on them,
// `extends` when it moves an end of the selection, shift being held.
typedef struct {
  bool found, pressed, extends;
  civue_text_unit unit;
  TextPlace at;
  uint32_t from, to;
} TextOffer;

// from where the press went down to where the pointer went, none while the
// channel is 0 or both places are one. `version` changes with either. both
// move once a frame, from `offer`, every message drawing the same ones.
typedef struct {
  Snowflake channel_id;
  TextPlace anchor, focus;
  bool dragging;
  uint64_t version;
  // the press it grows from, a civue_text_grip over many texts: the unit it
  // picked, where it went down and the unit's bytes there.
  civue_text_unit unit;
  TextPlace base;
  uint32_t base_from, base_to;
  TextOffer offer;
} TextSelection;

// the steps of the dialog adding a server.
typedef enum : uint8_t {
  NEW_GUILD_START,
  NEW_GUILD_INTENT,
  NEW_GUILD_CUSTOMIZE,
  NEW_GUILD_JOIN,
} NewGuildStep;

// what opens under a button, one at a time.
typedef enum : uint8_t {
  POPOVER_NONE,
  POPOVER_ACCOUNTS,
  POPOVER_INBOX,
  POPOVER_GUILD_MENU,
  POPOVER_INVITE,
  POPOVER_NEW_DM,
  POPOVER_NEW_GUILD,
  POPOVER_MESSAGE_MENU,
  POPOVER_REACT,
  POPOVER_FORWARD,
  POPOVER_VOICE_SOUND,
  POPOVER_VOICE_CAMERA,
  POPOVER_VOICE_SHARE,
  // how loud someone of the call is heard, and the sounds to play in it.
  POPOVER_VOICE_VOLUME,
  POPOVER_VOICE_BOARD,
  // the menus of the microphone and of the sound on the account's panel.
  POPOVER_AUDIO_INPUT,
  POPOVER_AUDIO_OUTPUT,
  POPOVER_GIFS,
  POPOVER_STICKERS,
  POPOVER_STICKER_INFO,
  POPOVER_EMOJIS,
  POPOVER_EMOJI_CARD,
  POPOVER_FORUM_VIEW,
  POPOVER_FORUM_TAGS,
  POPOVER_POST_TAGS,
  POPOVER_POST_MENU,
  POPOVER_PROFILE,
  POPOVER_DIRECTORY_MENU,
  POPOVER_EXPLORE_LANGUAGE,
  POPOVER_COMPONENT_SELECT,
} Popover;

// the side of what was clicked a profile card opens on.
typedef enum : uint8_t {
  PROFILE_RIGHT,
  PROFILE_LEFT,
} ProfileSide;

// the tabs of the full profile.
typedef enum : uint8_t {
  PROFILE_TAB_ABOUT,
  PROFILE_TAB_ACTIVITY,
  PROFILE_TAB_GUILDS,
  PROFILE_TAB_FRIENDS,
} ProfileTab;

// what a student hub has open over the window, one at a time.
typedef enum : uint8_t {
  HUB_DIALOG_NONE,
  // a server to list in the directory.
  HUB_DIALOG_ADD,
  // the category and description of an entry.
  HUB_DIALOG_EDIT,
  // asks before taking an entry out.
  HUB_DIALOG_REMOVE,
  // asks before leaving the hub.
  HUB_DIALOG_LEAVE,
  // the email that joins a school's hub.
  HUB_DIALOG_JOIN,
  // the name a new member goes by in the hub.
  HUB_DIALOG_NICK,
} HubDialog;

// the steps of the dialog that adds a server, as discord's.
typedef enum : uint8_t {
  ADD_CHOOSE,
  ADD_TEMPLATES,
  ADD_CUSTOMIZE,
  ADD_DETAILS,
  ADD_DONE,
} AddStep;

// the pages of the settings.
typedef enum : uint8_t {
  SETTINGS_APPEARANCE,
  SETTINGS_VOICE,
  SETTINGS_NOTIFICATIONS,
} SettingsPage;

typedef enum : uint8_t {
  INBOX_UNREADS,
  INBOX_MENTIONS,
  INBOX_BOOKMARKS,
} InboxTab;

typedef struct {
  Roster *roster;
  // the roster's current one, taken at the start of each frame.
  Session *session;
  civue_images *images;
  // the theme picked in the settings, and its colors.
  Theme theme;
  Look look;
  civue_scrollbar_look bars, thin_bars;

  // the account what is below belongs to, and what is open over the window.
  Snowflake account_id;
  Popover popover;
  // the status whose durations are listed beside the accounts' card, with
  // the row they hang from. `status_menu_open` is false for none.
  UserStatus status_menu;
  bool status_menu_open;
  civue_rect status_menu_row;
  // the tags the user may wear are listed under the accounts' card.
  bool tag_menu_open;
  // something is drawn over the window's buttons, and they are hidden for it.
  bool covers_buttons, buttons_hidden;
  // where the window's buttons cut into the panel's top right corner, as they
  // do on windows, empty where they do not.
  civue_rect notch;
  // the inbox's tab, and whether its mentions were asked for since it
  // opened.
  bool inbox_asked;
  InboxTab inbox_tab;
  // the session notice shown last, see session->notice, the session it came
  // from, when it goes away and the timer that redraws then.
  uint64_t notice_seen;
  const Session *notice_session;
  double notice_until;
  PlatformTimer *notice_timer;
  // how wide the user made the sidebar.
  float sidebar_width;
  // the folder the rail is in, 0 at its top, and the one it shows while it
  // slides out of it.
  Snowflake rail_folder, rail_shown;
  // the guild open when the rail last looked, and the frames left to bring
  // one opened elsewhere in view.
  Snowflake rail_guild;
  uint8_t rail_reveal;
  // how many times the rail snapped to a folder, for its slide to start
  // anew where it is.
  uint32_t rail_snaps;
  // the channels opened, the latest last.
  Ids visits;
  // the launcher: what it lists and the row picked. it keeps to the
  // channels of `launcher_guild` when `launcher_scoped`.
  bool launcher_open, launcher_scoped;
  uint8_t launcher_kind;
  Snowflake launcher_guild;
  char *launcher_query;
  int32_t launcher_pick;

  // the guild whose channels show, 0 for the direct messages.
  Snowflake guild_id;
  CIVUE_VEC(LastChannel) last_channels;
  bool members_hidden;

  // the login form.
  char *login, *password, *code;
  SessionMfaMethod mfa_method;
  Captcha captcha;
  uint64_t captcha_version;

  // the composer.
  char *draft;
  Snowflake reply_to;
  bool reply_ping;
  // the message being edited, its text in `draft` and what was typed before
  // in `kept_draft`.
  Snowflake editing;
  char *kept_draft;
  bool focus_composer;
  // the menu of the composer's plus is open.
  bool upload_menu;
  // the file whose modal is open, 0 for none, and what its fields hold.
  uint32_t upload_editing;
  char *upload_name, *upload_alt;
  bool upload_spoiler;
  // why files were refused, shown over the window until dismissed. empty
  // for nothing.
  char upload_title[64], upload_body[224];
  // the message typed is longer than discord takes.
  bool long_message;
  // the message typed holds an emoji sent as a link where the user may not
  // embed links: FakeNitro's notice asks before it goes.
  bool fake_ask;
  // the gif picker: the composer it opens over and the button that opens
  // it, the page it shows and the title of a page of results, what its
  // search holds and since when, and the players of the gifs in view.
  civue_rect gif_anchor, gif_button;
  uint8_t gif_page;
  char *gif_title;
  char *gif_search;
  double gif_typed_at;
  bool gif_focus;
  struct GifPlayers *gif_players;
  // the sticker picker: the composer it opens over and the button that
  // opens it, what its search holds, the sticker pointed at and the section
  // it is in, where the pointer last was, and the sections folded away, a
  // guild's by its id.
  civue_rect sticker_anchor, sticker_button;
  char *sticker_search;
  bool sticker_focus;
  Snowflake sticker_inspected, sticker_section;
  civue_vec2 sticker_mouse;
  Ids sticker_folded;
  // the section its rail jumps to once laid out, 0 for none, and the one
  // its rail last showed in view.
  Snowflake sticker_jump, sticker_active;
  // the sticker whose menu a right click opened, 0 for none, and where.
  Snowflake sticker_menu;
  civue_vec2 sticker_menu_at;
  // the sticker that goes with what is typed, 0 for none, and the channel
  // it was picked in.
  Snowflake sticker_pending, sticker_channel;
  // the sticker of a message whose card is open while the app shows
  // POPOVER_STICKER_INFO: its message, which of its stickers, and what was
  // pressed.
  Snowflake sticker_message;
  uint32_t sticker_index;
  civue_rect sticker_info_anchor;
  // the emoji picker: the composer it opens over and the button that opens
  // it, and what it shows, see emojis.c.
  civue_rect emoji_anchor, emoji_button;
  bool emoji_fresh;
  struct EmojiPicker *emojis;
  // the menu of a message open while the app shows POPOVER_COMPONENT_SELECT:
  // its message, what its application knows it by, where it was drawn, the
  // options ticked, a bit each, and whether the user ticked any.
  Snowflake select_message;
  char *select_custom;
  civue_rect select_anchor;
  uint32_t select_picked;
  bool select_changed;
  // the emoji of a message whose card is open while the app shows
  // POPOVER_EMOJI_CARD, and where it was drawn.
  Snowflake card_emoji;
  char *card_emoji_name;
  bool card_emoji_animated, card_emoji_fake;
  civue_rect card_emoji_at;

  // the message list: whether it follows its end, and what it held last
  // frame, to stay put when history arrives over it.
  Snowflake list_channel;
  bool stick;
  double unstuck_at;
  float list_height, from_bottom;
  Snowflake list_last;

  // the message under the pointer, and its toolbar's rect, which holds the
  // hover while the pointer is over it.
  Snowflake hover_message, hover_next;
  civue_rect toolbar_rect;
  // the message a menu, an emoji picker or a forward is open for, the
  // toolbar it opened from and what its search holds.
  Snowflake menu_message;
  civue_rect menu_anchor;
  char *menu_search;
  // its row that deletes was pressed once, and its search is to be focused.
  bool menu_armed, menu_focus;
  // a right click opened it at the pointer, over a link or an image of the
  // message, which it offers too.
  bool menu_at_pointer;
  char *menu_link;
  ImageRef menu_image;
  // what was under a right click in a message this frame, set by its nodes
  // for the message to take.
  char *context_link;
  ImageRef context_image;

  // the words dragged over in the messages of a channel.
  TextSelection selection;

  // the friends page: its tab, what its search holds, and the timer that
  // redraws it while a counter of elapsed time shows.
  FriendsTab friends_tab;
  char *friends_search;
  PlatformTimer *friends_tick;
  // the add friend form: the username and the note typed, whether it may be
  // sent, whether its field had the focus last frame, and the challenge
  // discord asked for.
  char *friend_tag, *friend_note;
  bool friend_ready, friend_focused;
  Captcha friend_captcha;

  // the guilds whose muted channels are hidden.
  Ids hide_muted;
  // the new conversation: what its search holds and the friends picked.
  char *pick_search;
  Ids picks;
  // the dialog adding a server: its step, the template, name and icon file
  // of a new one, the invite typed to join one and the challenge discord
  // asked for.
  NewGuildStep new_guild_step;
  uint8_t new_guild_template;
  char *guild_name, *guild_icon, *guild_icon_error, *guild_invite;
  Captcha join_captcha;
  // the invite's link was copied since it opened, and it opened from the
  // call rather than from the guild's name.
  bool invite_copied, invite_from_call;

  // the open voice channel shows its chat beside its call, and how wide,
  // 0 until the preferences were read.
  bool voice_chat;
  float call_chat_width;
  // the call of a private channel that has pictures takes the whole page,
  // its chat hidden, or is as tall over it as the user made it: 0 until the
  // preferences were read, negative for half the page.
  bool call_no_chat;
  float call_height;
  // the channel whose call is over the whole window, 0 for none, whether
  // the window went fullscreen for it and was seen so since.
  Snowflake call_full;
  bool call_made_full, call_seen_full;
  // the private channel whose call is filmed as soon as it is joined, 0 for
  // none.
  Snowflake film_pending;
  // what a menu of the call lists, by AudioKind, as the machine had them
  // when it opened, with the name of the system's own of each.
  AudioDevice *devices[3];
  size_t ndevices[3];
  char default_names[3][96];
  // audio_devices_version as they were taken.
  uint32_t devices_seen;
  // the list open beside the menu, an AudioKind, -1 for none, and the row
  // it opened from.
  int8_t voice_side;
  civue_rect voice_side_row;

  // the voice channel asked for while in a call in another, 0 for none.
  Snowflake voice_switch;
  // whose tile the call shows large, 0 for all of them the same, and
  // whether it is the screen they share rather than them.
  Snowflake stage_focus;
  bool stage_focus_screen;
  // who POPOVER_VOICE_VOLUME is about, whether it is the screen they share,
  // and what it opened from.
  Snowflake volume_user;
  bool volume_screen;
  civue_rect volume_anchor;
  // how a screen is shared: how tall and how many pictures a second at
  // most, 0 for what discord gives everyone, and without what it plays.
  uint16_t share_tall;
  uint8_t share_fps;
  bool share_quiet;
  // the dialog that asks what to share is open.
  bool share_open;
  // the camera runs for a call rather than for the settings' preview.
  bool filming;

  // the settings: the part of their page the sidebar points at, the kind
  // whose list of devices is open under its box, -1 for none, and that box.
  bool settings_open;
  // the page shown, a SettingsPage.
  uint8_t settings_page;
  uint8_t settings_part;
  int8_t settings_select;
  civue_rect settings_select_rect;

  // the directory shown: its tab, a DirectoryCategory or -1 for its home,
  // what its search field holds, and the words searched, null for none.
  int8_t directory_tab;
  char *directory_field;
  char *directory_query;
  // the guild of the card whose menu is open, and its button.
  Snowflake directory_entity;
  civue_rect directory_anchor;
  // a guild joined from a directory, opened once it arrives.
  Snowflake directory_join;

  // the servers anyone may find show in place of the friends: the tab, a
  // DiscoveryTab, what the search field holds, the button its languages
  // open under and what finds one of them.
  bool exploring;
  uint8_t explore_tab;
  char *explore_field;
  civue_rect explore_anchor;
  char *explore_language_search;
  // what the page lists, an ExploreMode, and what its applications keep,
  // see apps.c.
  uint8_t explore_mode;
  struct ExploreApps *explore_apps;
  // the dialog that lets an application in, see authorize.h.
  struct AuthorizeUi *authorize;

  // the hub's dialog, the directory it is about, and the guild it adds,
  // edits or removes, or the hub it leaves.
  HubDialog hub_dialog;
  Snowflake hub_channel, hub_entity;
  AddStep add_step;
  // the add dialog shows the servers already added, and the template the
  // new server starts from, -1 for none.
  bool add_listed;
  int8_t add_template;
  // the server added is made by the dialog.
  bool add_new;
  char *new_server_name;
  // what the entry says and its DirectoryCategory, 0 before one is picked,
  // and whether the list of categories is open.
  char *entry_description;
  uint8_t entry_category;
  bool category_open;
  // the student hub join: the email, the code, the school for the
  // waitlist, and the search over the schools.
  char *hub_email, *hub_code, *hub_school, *hub_search;
  // the nickname asked for in a hub just joined.
  char *nick;
  Snowflake nick_guild;

  // the spoilers the user clicked.
  CIVUE_VEC(civue_id) revealed;

  // the profile card open while the app shows POPOVER_PROFILE: whose, seen
  // from which guild, 0 for none, and by what it opened.
  Snowflake profile_user, profile_guild;
  civue_rect profile_anchor;
  ProfileSide profile_side;
  // bumped as a card or the full profile opens, for their animations, and
  // whether the card's menu or all its roles show.
  uint32_t profile_opens;
  bool profile_menu, profile_roles;
  // the full profile over the window, 0 for none, and its tab.
  Snowflake modal_user, modal_guild;
  ProfileTab modal_tab;
  // what the card's message box holds, and the note being written, null
  // while it is not.
  char *profile_message, *profile_note;
  Snowflake note_user;
  // the videos playing and the media open over the window, see media.h.
  struct Media *media;

  // the forum shown: the one what follows is about, what its search holds
  // and since when, the tags it filters by, and the order and the layout
  // the user chose over the forum's, -1 for its own.
  Snowflake forum_id;
  char *forum_search;
  double forum_typed_at;
  Ids forum_tags;
  int8_t forum_sort, forum_layout;
  bool forum_match_all;
  // the post being written in it, and the tags it will wear.
  bool post_open, post_focus;
  // posting was tried, so what it lacks is said.
  bool post_tried;
  char *post_title, *post_body;
  Ids post_tags;

  // a guild's settings and its channels being made or moved, see server.h.
  struct ServerUi *server;
  // the list that completes what the composer holds, see complete.h.
  struct Complete *complete;
} App;

// forgets what was shown and typed, for another account.
void app_reset(App *app);
void app_select_guild(App *app, Snowflake guild_id);
void app_select_channel(App *app, Snowflake channel_id);
Channel *app_channel(App *app);
Guild *app_guild(App *app);
[[gnu::pure]] bool ids_has(const Ids *ids, Snowflake id);
// adds `id`, or removes it when it is there.
void ids_toggle(Ids *ids, Snowflake id);

// whether a spoiler was pressed, and presses one.
[[gnu::pure]] bool app_revealed(const App *app, civue_id spoiler);
void app_reveal(App *app, civue_id spoiler);
// draws the window in `theme` from now on, and at the next launch.
void app_set_theme(App *app, Theme theme);

static inline void app_toggle(App *app, Popover popover) {
  app->popover = app->popover == popover ? POPOVER_NONE : popover;
}

#endif
