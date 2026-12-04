#ifndef QUARREL_UI_COMPONENTS_H
#define QUARREL_UI_COMPONENTS_H

#include "app.h"

void login_screen(App *app);
void connecting_screen(App *app);

// down the window's side: the direct messages, then the servers and the
// folders in the user's order. a folder pressed slides its servers in.
void server_rail(App *app);
// beside the rail: the open guild's channels, or the direct messages.
void sidebar_card(App *app);
// how the link to discord goes, floating at the foot of the open node while
// it is down for more than a blink.
void link_toast(App *app);
// the places to go after what is typed, over the window while
// `app->launcher_open`.
void launcher(App *app);
// command k opens the launcher, and its keys go to it while it shows. before
// anything else of the frame takes them.
void launcher_keys(App *app);
// opens the launcher, kept to the channels of `guild_id`, or to the direct
// messages for 0.
void launcher_show(App *app, Snowflake guild_id);
// the name of the folder the guild is in. false when it is in none.
bool guild_folder_name(App *app, Snowflake guild_id, char *out, size_t cap);
// a key of a shortcut as the keyboard's cap, after the command key's when
// `command`.
void keycap(const Look *k, bool command, const char *label);
// the first letter of each word, what discord shows for a guild without an
// icon.
void guild_acronym(const char *name, char *out, size_t cap);
// the guild's icon or its acronym over the open node, `size` points square.
void guild_icon(App *app, const Guild *guild, float size, bool lit);
// the dialog creating or joining a server while the app shows
// POPOVER_NEW_GUILD.
void new_guild(App *app);
// the guild's banner, which scrolls with its channels. nothing when it has
// none.
void guild_banner(App *app, const Guild *guild);
// what can be done with the open guild, under `anchor`, while the app shows
// POPOVER_GUILD_MENU.
void guild_menu(App *app, civue_rect anchor);
// a link that invites to the open guild, under `anchor` or `above` it,
// while the app shows POPOVER_INVITE.
void invite_card(App *app, civue_rect anchor, bool above);
// the friends to start a conversation with, under `anchor`, while the app
// shows POPOVER_NEW_DM.
void new_dm(App *app, civue_rect anchor);
void channel_list(App *app, Guild *guild);
// what stands before a channel's name: a hash, a speaker, a bubble...
[[gnu::pure]] civue_icon channel_icon(const Channel *c);
// who is in the voice channel, under its row. nothing for an empty one.
void voice_members(App *app, const Channel *c);
// the call the account is in, over the account's panel: how it goes, the
// camera, the share and the way out. the microphone and the sound are on
// the account's panel under it. nothing outside a call.
void voice_panel(App *app);
// the account's panel at the foot of the sidebar, as discord's: who is
// signed in, the microphone and the sound with their menus, the settings.
void user_panel(App *app);
// the menu of the microphone or of the sound over `anchor`, while the app
// shows its popover: the device, how loud, and the voice settings.
void audio_menu(App *app, civue_rect anchor, AudioKind kind);
// joins a voice channel, after asking when that leaves a call and the
// user wants to be asked.
void voice_join(App *app, Snowflake channel_id);
// asks whether to leave the call for `app->voice_switch`, while it is set.
void voice_switch_dialog(App *app);
// the calls that ring any account, each with who calls and a button to
// decline and one to answer, over whatever the window shows.
void call_cards(App *app);
// how a call shares the page with the chat of its channel, as the client's
// layouts.
typedef enum : uint8_t {
  // a private call nobody films in: a band of avatars over the chat.
  CALL_MINIMUM,
  // a private call with pictures: over the chat, as tall as the user made
  // it.
  CALL_NORMAL,
  // the whole page, or what a chat beside it leaves.
  CALL_NO_CHAT,
} CallLayout;

// the layout the call of the channel takes now.
CallLayout call_layout(App *app, const Channel *c);
// the call of a channel over the open node: who is in it with what their
// cameras film and the screens they share, the channel's header over them,
// and the microphone, the camera, the share and the way out under them.
void voice_stage(App *app, Channel *c, CallLayout layout);
// the header of a channel's page. `over_call` when it is drawn over a call,
// whose ground it takes.
void chat_header(App *app, Channel *c, bool over_call);
// turns the camera on or off in the account's call.
void stage_film(App *app, bool on);
// shares a screen in the account's call, asking which where Quarrel may
// list them and leaving it to the system elsewhere, or stops sharing it.
void stage_share(App *app);
// asks what to share and how, while `app->share_open`.
void share_dialog(App *app);
// stops the camera once its call is over or the system refused it, and has
// it follow the one picked. gives the window back once the call that took
// it whole is over or not shown, and closes the dialog that asks what to
// share once there is no call to share in. every frame.
void stage_follow(App *app);
// stops the camera, unless a call films with it.
void camera_rest(App *app);
// takes the machine's devices into `app->devices`, as a menu of them opens.
void devices_list(App *app);
// takes them again once one came or went. for every frame that shows them.
void devices_follow(App *app);
// the device in use of a kind in `app->devices`, -1 for the system's own.
int device_picked(const App *app, AudioKind kind);
// a slider from 0 to `most` over a node of its own, its new value when it
// moved. `let_go` once the drag ended.
float volume_slider(App *app, civue_id id, float value, float most,
                    bool *let_go);
// how loud `level` is, 0 to 1, as `bars` bars over the open node.
void level_bars(App *app, float level, int bars);
// the settings over the whole window, while `app->settings_open`.
void settings_dialog(App *app);
// opens the settings on `page`.
void settings_show(App *app, SettingsPage page);
// the direct messages, the latest first, in what is left of the open node.
void private_list(App *app);
// the saved accounts, the status and the way out over `anchor`, while
// the app shows POPOVER_ACCOUNTS. a press on `anchor` is left to what opened
// it.
void account_switcher(App *app, civue_rect anchor);
// the mentions waiting in the accounts that are not shown.
uint32_t accounts_waiting(App *app);
// the button opening what waits to be read and what mentions the user, at
// the end of a page's header.
void inbox_button(App *app);
// what the session last told of something the user did, at the foot of the
// window for a moment.
void notice_toast(App *app);
// the saved accounts under the login form, nothing when there is none.
void account_choices(App *app);

void chat(App *app, Channel *channel);
// the posts of a forum or a media channel, and the way to write one.
void forum_page(App *app, Channel *forum);
// the tags a post wears, as a row of small pills, `most` of them and a
// count of the others. nothing when it wears none.
void post_tags(App *app, const Channel *post, size_t most);
// a tag as a pill, small or not.
void tag_pill(App *app, const ForumTag *tag, bool small);
// what can be done with a post, under `anchor`, while the app shows
// POPOVER_POST_MENU.
void post_menu(App *app, Channel *post, civue_rect anchor);
void message_list(App *app, Channel *channel);
// a message of `c` alone, under its author and without its toolbar, in a
// node `width` points wide.
void message_preview(App *app, const Channel *c, const Message *m,
                     float width);
// what a message that is a line of its own says after its author's name,
// `other` being who it is about. `out` or words of its own.
const char *message_system_text(const Message *m, char *out, size_t cap,
                                const char *other);
void composer(App *app, Channel *channel);
// a button of the composer's row in a node known by `id`, lit while what
// it opens is `open`. `label` hints at it unless null, `at` takes its place
// unless null.
civue_button_state composer_button(App *app, civue_id id, civue_icon icon,
                                   bool open, const char *label,
                                   civue_rect *at);
// the gifs to send to the channel over the composer, while the app shows
// POPOVER_GIFS. lets go of their players once it does not.
void gif_picker(App *app, Channel *channel);
// opens the picker over `anchor`, the composer, or closes it.
void gif_picker_toggle(App *app, civue_rect anchor);
// opens it on what `query` finds, as the gif command does.
void gif_picker_search(App *app, civue_rect anchor, const char *query);
// lets go of the players of the gifs no frame drew lately. once a frame.
void gif_players_sweep(App *app);
void gif_players_free(App *app);
// the stickers of the user's guilds to send to the channel over the
// composer, while the app shows POPOVER_STICKERS.
void sticker_picker(App *app, Channel *channel);
// opens the picker over `anchor`, the composer, or closes it.
void sticker_picker_toggle(App *app, civue_rect anchor);
// the composer's button that opens it.
void sticker_button(App *app, civue_rect box);
// the sticker that goes with the channel's next message, 0 for none.
Snowflake sticker_pending(App *app, const Channel *c);
// `content` with a link to the sticker after it, from malloc, where discord
// would refuse the sticker itself: Vencord's FakeNitro. null for one that
// goes as it is.
char *sticker_linked(App *app, const Channel *c, Snowflake sticker_id,
                     const char *content);
// it over the composer's field, with the way to take it back. nothing
// without one.
void sticker_tray(App *app, const Channel *c);
// a sticker of a message in a node known by `id`, moving or still, which
// opens its card when pressed if it `opens` one.
void sticker_in_message(App *app, civue_id id, const Message *m, size_t index,
                        const Sticker *sticker, bool moving, bool opens);
// the card of the sticker pressed in a message of the channel, while the
// app shows POPOVER_STICKER_INFO.
void sticker_info(App *app, Channel *c);
// adds `text` at the end of what the composer holds, a space between.
void composer_append(App *app, const char *text);
// puts `text` where the composer's caret is, at its end when it has none.
void composer_insert(App *app, const char *text);

// an emoji picked: one of a guild by its id and name, or one of unicode,
// `name` its utf-8 and `id` 0.
typedef struct {
  Snowflake id;
  const char *name;
  bool animated;
} ReactionPick;

// what an emoji is picked for, which decides the ones used the most.
typedef enum : uint8_t {
  EMOJI_FOR_CHAT,
  EMOJI_FOR_REACTION,
} EmojiUse;

// the client's picker without its tabs.
constexpr float EMOJI_CARD_WIDTH = 498;
constexpr float EMOJI_CARD_HEIGHT = 440;

// the emojis of the user's guilds and of unicode as a card over `card`,
// with a search, the guilds on its side and what is pointed at under them.
// true when one was picked, `keep` when the card is to stay for another.
// `fresh` on the first frame it is open for something, to start anew.
bool emoji_card(App *app, const Channel *c, EmojiUse use, bool fresh,
                civue_rect card, ReactionPick *out, bool *keep);
// the picker over the composer, while the app shows POPOVER_EMOJIS.
void emoji_picker(App *app, Channel *channel);
// opens it over `anchor`, the composer, or closes it.
void emoji_picker_toggle(App *app, civue_rect anchor);
void emoji_picker_free(App *app);
// what a key of the user's settings is where `c` is, when the user may use
// it there: the first name of an emoji of unicode or the id of a guild's.
bool emoji_pick_by_key(App *app, const Channel *c, const char *key,
                       ReactionPick *out);
// what the composer shows in place of the emojis its text names.
const civue_field_inlays *composer_inlays(App *app, Channel *c);
// an emoji of a message was pressed: its card opens by `at`. `fake` for
// one that is a link to its picture, as FakeNitro sends them.
void emoji_card_open(App *app, Snowflake id, const char *name, bool animated,
                     bool fake, civue_rect at);
// the card of the emoji of a message, while the app shows
// POPOVER_EMOJI_CARD.
void emoji_info_card(App *app, Channel *channel);

// the emojis the user reacts with the most that the channel can use, the
// most used first. none until discord said which.
size_t quick_reactions(App *app, const Channel *c, ReactionPick *out,
                       size_t max);
// adds the reaction, or takes it back when the user already gave it.
void react_with(App *app, const Message *m, ReactionPick pick);
// opens `popover` for the message by `anchor`, or closes it when it is the
// one open.
void message_popover(App *app, Popover popover, const Message *m,
                     civue_rect anchor);
[[gnu::pure]] bool message_popover_open(const App *app, const Message *m);
// the menu of a right click at `at`, with what this frame put under it.
void message_menu_at(App *app, const Message *m, civue_vec2 at);
// puts the words selected in the channel's messages on the clipboard.
void selection_copy(App *app, const Channel *c);
// what is open for a message of the channel: POPOVER_MESSAGE_MENU,
// POPOVER_REACT or POPOVER_FORWARD.
void message_popovers(App *app, Channel *c);
// what an application built the message with, its cards, texts, pictures,
// buttons and menus, under the open node in `room` points. `id` is what
// their keys hang from. nothing for a message without any.
void message_components(App *app, const Message *m, Snowflake guild_id,
                        civue_id id, float room);
// the options of the menu pressed in a message of the channel, while the
// app shows POPOVER_COMPONENT_SELECT.
void component_select(App *app, Channel *channel);
// "12 bytes", "1.50 KB" or "3.20 MB".
void format_bytes(uint64_t size, char *out, size_t cap);
// a file as a card: its name, which opens it, and its size.
void file_card(App *app, civue_id id, const Attachment *a);
// puts the message's text in the composer to be edited.
void app_edit_message(App *app, const Message *m);
void member_list(App *app, Channel *channel);

// opens the profile card of a user by `anchor`, seen from a guild, 0 for
// none, or closes it when it is the one open.
void profile_open(App *app, Snowflake user_id, Snowflake guild_id,
                  civue_rect anchor, ProfileSide side);
// a press on the open node opens the user's profile card by it. true when
// it did.
bool profile_trigger(App *app, Snowflake user_id, Snowflake guild_id,
                     ProfileSide side);
// the same for a name, underlined while pointed at, the card opening on its
// right.
bool profile_name_trigger(App *app, Snowflake user_id, Snowflake guild_id);
// the card of `app->profile_user` while the app shows POPOVER_PROFILE.
void profile_popout(App *app);
// the full profile of `app->modal_user` over the whole window.
void profile_modal(App *app);
// a hub's ways in over its channels: joining the servers it lists, adding
// one and inviting people.
void hub_rows(App *app, Guild *guild);
// the servers a directory channel lists, in place of a chat.
void directory_page(App *app, Channel *channel);
// the dialog a hub has open over the window, see `app->hub_dialog`.
void hub_dialogs(App *app);
// asks for the email that joins a school's hub.
void hub_join_open(App *app);
// the blue that fades from the left of discord's discovery banners, over
// `r`.
void discovery_gradient(const Look *k, civue_rect r);

// the servers anyone may find, in place of the friends while the app is
// `exploring`.
void explore_page(App *app);
// the ways around it, in place of the conversations in the sidebar.
void explore_nav(App *app);
// shows them.
void explore_open(App *app);
// opens the server asked for from the page once it came, and stops looking
// at the ones left. for every frame of a ready session.
void explore_frame(App *app);
// what says the open guild is only looked at, with the way to join it.
// nothing for a guild the user is in.
void preview_bar(App *app);
// asks for the name the user goes by in a hub.
void hub_nick_open(App *app, Snowflake guild_id);
// asks before leaving a hub.
void hub_leave_open(App *app, Snowflake guild_id);
void friends_page(App *app);

// the composer's files: the plus and its menu, the tray over the field, the
// zone files are dropped on, and the dialogs about them.
void upload_button(App *app, Channel *c);
void upload_tray(App *app, Channel *c);
void upload_drop_zone(App *app, Channel *c);
void upload_dialogs(App *app, Channel *c);
// takes files, a picture or a long text from the clipboard into the tray.
// false when it holds none of these, for the field to paste.
bool upload_paste(App *app, Channel *c);
// how a pending message's files go up, under it.
void upload_progress(App *app, Channel *c, const Message *m);
// longer than discord takes from the user.
bool upload_message_too_long(App *app, const char *draft);
void upload_clear_draft(App *app);

#endif
