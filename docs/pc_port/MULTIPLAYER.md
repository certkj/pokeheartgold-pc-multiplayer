# Online multiplayer

Two to four players connect to a server, each with their own save and story.

- **See each other** in the overworld, with the following Pokemon: walking,
  running, on the bike, surfing. Indoors too, and across the borders of outdoor
  maps. Players can be on different maps and walk through each other.
- **Trade and battle**: stand in front of another player and press **A**. The
  menu offers a trade, a single battle, a double battle and, with four players
  online, a 2-on-2 battle. The other player is asked first.
- **Fight trainers together**: before a trainer battle, the game asks "Wait for a
  friend to fight this trainer together?".
- A wild encounter concerns only the player who found it. While somebody is in a
  battle, a menu or a dialogue, the others play on.

### Battles between players

Teams start in full health and nothing that happens stays: no lost HP, no
experience, no money. The connection of the DS games (Union Room, Pokemon
Center) is not needed. If somebody goes offline, the battle ends without a
winner.

### Trades

The game's own trade screen; both saves are written at the end of each trade, as
in the original. Pokemon that evolve by trading do.

### Trainer battles together

1. The player who meets the trainer (the owner) chooses **YES**: "Waiting for
   player...". **NO**, or **B** while waiting, starts the usual battle alone; it
   then counts only for that player.
2. Everybody else is asked, wherever they are, as soon as they are free (a note
   at the top of the screen tells those in a menu or a battle). The first to
   accept joins.
3. Each player chooses a team of three Pokemon (fewer if fewer can battle), in
   the order they fight. Fainted Pokemon and Eggs cannot be chosen.
4. The battle is a double battle: one Pokemon of each player at a time, against
   two trainers, or against one trainer who sends out two. A trainer with
   a single Pokemon sends out a second one like it.
5. Each player gets the whole prize money and the Exp. Points for their own
   team, with new levels, moves and evolutions, after the battle.
6. An ordinary trainer then counts as beaten in **both** saves.
7. Gym leaders, rivals and other battles of the story count for the friend too:
   the badge, the TM and what the victory changes in the story. This needs the
   friend's story to be at the same point; for a gym, the friend must have been
   to its town. Otherwise the friend only gets money and experience, and the
   battle still waits in their own game. Whitney and Clair hand over their badge
   later, as always: the friend goes on from there.

Each player can use their own bag: choosing an item takes the turn, and both
see it used. Poke Balls are blocked by the trainer.

If the friend finishes the battle after all your Pokemon fainted, you win too,
and your first Pokemon gets back up with 1 HP. If everybody's Pokemon faint,
both players lose money, as after any lost battle, and wake up at their own
Pokemon Center.

Limits:

- The Elite Four, the Champion and Red count only for the owner.
- One cannot run, as from any trainer.
- Battles in which a character of the story fights at your side are not shared.
- If the friend goes offline, the owner fights the trainer alone, from the start.

## Play

One person runs the server, `hgmp_server.exe`. It needs no ROM and can run on
the same computer as the game.

```
hgmp_server.exe --password OURPASSWORD
```

(`--port N` changes the port, 7820 by default. Without `--password` it asks.)

Then each player, in the game: open the **Online** tab at the bottom right (or
press **F6**), click a line to type a name, the server address and the password,
then **Connect**. Tab or the arrows change line, Ctrl+V pastes, Enter connects,
Esc gives the keyboard back to the game. When connected, the tab shows
who is online.

The name and the server are remembered, not the password. To fill in everything
beforehand, use `config.ini`:

```
[multiplayer]
name = Red
address = 203.0.113.7
password = OURPASSWORD
```

(That file is plain text, readable by anybody who uses the computer.) Or connect at start-up:

```
pokeheartgold.exe --connect 203.0.113.7 --password OURPASSWORD --name Red
```

Which address to give:

| The server runs on | Address |
|---|---|
| the same computer | `127.0.0.1` |
| the same home network | the local address shown by `ipconfig` (`192.168.…`) |
| the internet | the public address of the server's router, which must forward **TCP port 7820** to the server's computer |

If the router cannot forward ports, a virtual network (Tailscale, ZeroTier…)
does the job: use the address it gives to the server's computer. The first time,
Windows asks whether the server may use the network: allow it.

Another port: `address:port`, or `[address]:port` for IPv6.

Everybody must run the **same version** (and a server of the same release), shown in the Online tab. It
is computed from the C source code, so two people who built the same commit have
the same one, and any change to the code gives a new one. The first player in
decides which version the server accepts, until everybody has left. ROM language
and `mods/` are not compared.

The password itself is never sent (HMAC-SHA256 of a random challenge), but the
rest of the connection is not encrypted. Do not reuse a password that protects
something else.

## Test

Two games on one computer need two saves:

```
hgmp_server.exe --password test123
pokeheartgold.exe --save red.bin  --name Red  --connect 127.0.0.1 --password test123
pokeheartgold.exe --save blue.bin --name Blue --connect 127.0.0.1 --password test123
```

`PHG_TEST_MP_LOG=1` logs every step sent and shown. `PHG_TEST_MP_VERSION=other` (environment) makes a game claim another version, to
see it refused.

Automatic test, without a ROM: `ctest --test-dir build-clang -R mp_test --output-on-failure`
(after building the targets `hgmp_server` and `phg_mp_testclient`).

## Code

| File (`src/platform_pc/mp/`) | Role |
|---|---|
| `mp_common.h`, `.c` | protocol (documented in the header), sockets, password proof; shared by both sides |
| `mp_server.c` | the server: one thread, one `select()` loop |
| `mp_client.h`, `.c` | the game's connection, in its own thread; the game reads events with `mp_client_poll()` |
| `mp_position.h` | what is sent about a player: place, look, following Pokemon |
| `mp_field.h`, `.c` | the other players as map objects of the game; called by `FieldSystem_Main()` |
| `mp_link.h`, `.c` | invitations, and linking the games of a session with the game's own wireless code |
| `mp_coop.h`, `.c` | trainer battles fought by two players |
| `mp_coop_bag.c` | the bag in these battles |
| `mp_story.h`, `.c` | gym leaders, rivals...: what the owner's script changes, made in the friend's save |
| `mp_dialog.h`, `.c` | the game's message box and menus, for the ones above |
| `../nitro/wm_pc.c` | the DS radio: its packets go through the server during a session |
| `mp_ui.h`, `.c` | messages over the top screen, and the Online tab of the settings area (`../ui_pc.c`) |

`MP_PROTOCOL` must be raised whenever a message changes.

Talking to a player with the game's message box is learnt from
[MultiMon](https://github.com/Heyitstyler/MultiMon) (MIT, Copyright (c) 2026
Heyitstyler).

Test hooks for battles: `PHG_TEST_TRAINER=ID[+ID2]:FRAME` starts a trainer
battle, with the offer to wait for a friend; `5000+N` runs script N of the map
instead, `5000` logs what each battle of the story would change for a friend.
`PHG_TEST_TEAM=214` chooses the team.
