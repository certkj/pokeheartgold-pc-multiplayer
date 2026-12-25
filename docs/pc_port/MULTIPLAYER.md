# Online multiplayer

Work in progress. In this version players connect to a server and **see each
other in the overworld**, with their following Pokemon: walking, running, on the
bike, surfing, jumping ledges.

- You see each other on the same map, indoors too, and across the borders of
  outdoor maps. Somebody on another map appears when you meet again.
- You can walk through each other, and pressing A in front of somebody does
  nothing yet.
- During a battle, a menu or a dialogue, that player stands still for the others,
  who play on as usual.
- NPCs move on their own in each game, and each save has its own story.
- Other players are never written to your save.

Planned: trades and versus battles, then co-op trainer battles.

## Play

One person runs the server, `hgmp_server.exe`. It needs no ROM and can run on
the same computer as the game.

```
hgmp_server.exe --password OURPASSWORD
```

(`--port N` changes the port, 7820 by default. Without `--password` it asks.)

Then each player, in the game: **F6**, type a name, the server address and the
password, **Enter**. Tab or the arrows change line, Ctrl+V pastes, Esc or F6
closes the panel. The game keeps running behind it. When connected, F6 shows
who is online.

To avoid typing them each time, fill in `config.ini`:

```
[multiplayer]
name = Red
address = 203.0.113.7
password = OURPASSWORD
```

(The game never changes `config.ini`. If yours was written by an older version,
add these lines at the end.) Or connect at start-up:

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

Everybody must run the **same version** (and a server of the same release), shown at the bottom of the F6 panel. It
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
| `mp_ui.h`, `.c` | messages and F6 panel, drawn over the top screen in `pc_gfx_present()` |

`MP_PROTOCOL` must be raised whenever a message changes.
