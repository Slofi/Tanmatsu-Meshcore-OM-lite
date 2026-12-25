// SPDX-License-Identifier: MIT
// RPTR part 1's device glue (S514/EST-453): the radio requests, the receive hooks and the remembered passwords.
//
// ONE owner: nothing here transmits. Every request is a complete frame handed to om::mc::queueRptrFrame(), and the
// radio task performs it exactly like a DM. The receive hooks are called from mc_link's radio task; the page reads
// copies under lock()/unlock().
//
// NVS namespace "mcrp": `rem` (Remember passwords, default On, the L2's behaviour) and up to four RPT2
// { magic, key[32], name (display only), password[16] } blobs keyed "k0".."k3". The old RPT1 blobs ("e0".."e3")
// are kept as the rollback copy; the one-time conversion reads them. The password is written only after a
// successful login and is NEVER logged. S529: passwordForKey() returns it to the page for the login pre-fill and
// the Saved login sheet, which may DRAW it in clear on the user's own glass; the page clears its copy on close.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "mc_wire.h"
#include "rptr_model.h"
#include "rptr_ping.h"   // S527 rA: the separate ping slot's pure routing/sheet rules

namespace om {
namespace rptrlink {

using rptr::FoundList;
using rptr::LoginMachine;
using rptr::Status;

void begin();       // load the remembered passwords + the switch
void tick();        // scan window, login/status deadlines and the Ping step machine (main task loop)

bool scanStart();                                   // queue the zero-hop discover; false when nothing went out
// S526 rE: the SAME login by the row's key prefix. The list re-sorts as answers arrive (answers first, then
// favourites, then contacts by last heard), so the shell holds the focused prefix, not a stale index.
bool loginStartByKey(const uint8_t* prefix6, const char* password);
bool loginStart(int found_index, const char* password);
void logout();
bool statusRequest(bool login = false);              // refresh the open repeater's status; login arms ONE retry

// S556: the ONE repeater Ping engine (Map panel NODES > Ping and Nodes page > Ping). It never touches
// s_haveTarget / s_targetKey / s_login / s_status: an RPTR Manage session to the same repeater stays alive,
// and replies are attributed by the reflected tag / the waiting step (see rptr::routePingReplyEx). One Ping at
// a time device-wide (the UI also checks mc::nodePingActive() for a non-repeater Ping).
bool pingStart(const uint8_t pub[meshcore::kPubKeyBytes], const char* name);
// S556 B-I2: start the SAME Ping engine from the RPTR scan list for any scanned repeater carrying its
// full 32-byte key (no contact row needed; flood route when no stored route is known). False when the
// row is gone, the key is not full (rptr::pingFoundKeyNotice() says why), or another Ping is running.
bool pingStartFoundByKey(const uint8_t* prefix6);
// S556 F5: the Ping sheet's Password action. Restart the CURRENT Ping (same key) with a password typed in
// the sheet's field: empty clears the saved RPT2 record for this key and Pings blank; non-empty is used for
// this Ping (saved only after LOGIN_OK when Remember passwords is On). False when there is no Ping target.
// S556 F7-1: *passwordCleared (optional) reports whether an empty entry really erased a saved record, even
// when the new Ping then cannot start, so the UI can tell the user it WAS cleared.
bool pingRestartWithPassword(const char* password, bool* passwordCleared = nullptr);
bool pingActive();          // locks internally; true while a Ping is running
void pingCancel();          // Esc/close: stop waiting; packets already sent are not recalled
uint32_t pingSerial();      // locks internally; bumps on every state change (answer/timeout/cancel)
void pingSnapshot(rptr::PingResult* out);   // locks internally; copies the result for the sheet
bool pingPendingFor(const uint8_t pub[meshcore::kPubKeyBytes]);   // locks internally

// Receive hooks, called by mc_link's radio task. `signal_dbm` is OUR receive signal (0 = unknown).
void onControl(const meshcore::View& pkt, int signal_dbm);
bool onResponse(const meshcore::View& pkt, int signal_dbm);         // true when it was ours (session or Ping)
bool onPathReply(const meshcore::View& pkt, int signal_dbm);       // PATH from the session/ Ping target
bool onTrace(const meshcore::View& pkt, int signal_dbm);           // S556: the Ping's out-and-back TRACE

// Snapshot accessors: copy under the lock, then draw from the copy. `status_now_ms` is the caller's millis.
void lock();
void unlock();
const FoundList& found();          // lock() must be held
int repeaterContactTotal();        // lock() must be held: type-2 contacts seen by the last merge
const LoginMachine& login();       // lock() must be held
const Status& status();            // lock() must be held
uint32_t statusSerial();           // lock() must be held
// S529 round J: true from the request until its late window closes, so the page says a request is out while a
// slow answer can still arrive. The automatic lines use StatusPending::releasesAutomatic (the deadline), not this.
bool statusPending();              // lock() must be held
const char* target();              // lock() must be held
bool haveTarget();                 // lock() must be held

// Remembered passwords.
bool rememberEnabled();
bool setRememberEnabled(bool on);
int  rememberedCount();
// S529 P: the ONE rule -- an exact 32-byte public-key match. No name and no hex fallback exists anywhere.
bool hasRememberedKey(const uint8_t key[rptr::kPubKeyBytes]);
// Copy the saved password in clear to `out`. The page may SHOW it (login pre-fill, Saved login sheet) but must
// never log it; the Saved login sheet memset()s both its own buffer and the text when it closes.
bool passwordForKey(const uint8_t key[rptr::kPubKeyBytes], char* out, size_t cap);
bool forgetPasswordByKey(const uint8_t key[rptr::kPubKeyBytes]);   // forget ONE repeater's login (contact stays)
bool forgetAllPasswords();

// ------------------------------------------------------------------- EST-470: the safe settings (part 2a)
// ONE line in flight: every request here goes through settingsSend, which refuses while another is pending, so
// repeater never sees two commands at once and a lost answer can never be mistaken for the next one's.
// S516 (EST-474): a line that misses its deadline keeps its slot for one more deadline (rptr::CliPending::tick),
// so a SLOW answer still lands on its own row and the next line is held until that window closes.
// `a` (settingsReadStart(true)) runs the whole read ladder, `r` on a row runs only that row's line(s), and a
// successful login runs the first six by itself - every row shows a value the repeater itself answered, never a
// placeholder (a row not read yet draws "…").
//
// Accessors with "lock() must be held" are the same rule as the status ones above.
const rptr::Settings&    settings();        // lock() must be held
uint32_t                 settingsSerial();  // lock() must be held: bumps when a value changed
const rptr::CliPending&  cli();             // lock() must be held
bool                     cliBusy();         // lock() must be held: one line is still waiting for its answer
const char*              lastAnswer();      // lock() must be held: "" until the repeater has said something
bool                     lastAnswerBad();   // lock() must be held: the answer was an Error/ERR:/??: line
uint32_t                 answerSerial();    // lock() must be held: bumps on every answer and every "no answer"

// `all == false` reads the first kSetReadLoginCount lines only; `login == true` arms the login's one retry per
// missed line (S529 round L). Every manual `r`/`a` passes login == false, so its misses are final.
bool settingsReadStart(bool all = true, bool login = false);
bool settingsReadingAll();                 // lock() must be held: an `a` pass over the whole ladder is still running

// S529 round K: Enter on ONE unread settings row. Queues that row's own line (Position's two lines) through the
// EXISTING one-row ladder (s_readStep/s_readStop), never a second line beside one in flight. False when not
// logged in, when the row has no read line, or while another line/read pass owns the radio; the caller says so.
bool settingsReadRow(int row);             // locks internally
// True while a line OR a read pass (ordinary or regions) is in flight; the pure Enter rule uses this to Refuse.
bool settingsReadBusy();                   // lock() must be held
// The ONE row read started by settingsReadRow: Waiting until its line(s) answer or miss the late window.
// Answered/NoAnswer stay readable until the next settingsReadRow/login/logout, so the page can replay exactly
// once. Idle when no Enter-triggered row read has ever run in this session.
enum class SettingsRowReadState : uint8_t { Idle = 0, Waiting, Answered, NoAnswer };
SettingsRowReadState settingsRowReadState();   // lock() must be held
int                  settingsRowReadRow();     // lock() must be held: the row, -1 when none
// S528 v113: Enter on the REGIONS heading: queue `region list allowed`, `region list denied` and
// `region default` (three reads, one line at a time, after anything already in flight). False only when
// there is no logged-in target. `r` queues the same three at the END of its ordinary ladder.
bool regionsReadStart();
// Queue ONE line; false when one is already in flight. `second` is the follow-up line a Position change needs
// (`set lat` and `set lon` are two commands): it goes out only if the first one answers OK, so a refused half
// never leaves the repeater with a half-applied position.
bool settingsSend(const char* line, int row, bool is_read, const char* second = nullptr);
// The repeater's CLI answer, from the radio task. True only when it IS one (a TXT_MSG sealed with the login
// target's key whose type is CLI_DATA), so a PLAIN text from that same node falls through to the DM code and a
// CLI answer never lands in a DM thread, never raises the new-message pop-up and never lights the Chat dot.
bool onCliAnswer(const meshcore::View& pkt);

}  // namespace rptrlink
}  // namespace om
