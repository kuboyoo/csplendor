[日本語](USI.md)

# USI Protocol Specification

> For implementation extensions such as `/pay:` and `?C<id>`, and for connection examples, see the [README](../README.md#usiプロトコル) (in Japanese).
> csplendor supports two players only. Do not confuse this with the player counts in the general protocol description below.

**Full name:** USI: Universal Splendor Protocol<br>
**Version:** 1.0 Draft<br>
**Date:** 2026-02-11<br>
**Inspired by:** Universal Shogi Interface (USI) / Universal Chess Interface (UCI)

---

## 1. Overview

USI is a **standard communication protocol** between a Splendor AI engine and a GUI (or a game manager).
It is modelled on the shogi USI protocol and the chess UCI protocol, so that AIs written by different
developers can play and be evaluated through one common interface.

### 1.1 Design principles

1. **Text based**: all communication is 7-bit ASCII text over standard input (stdin) and standard output (stdout). Each command ends with a newline `\n`.
2. **Stateless engine**: the engine receives the complete position with the `position` command. The engine does not rely on its internal state staying consistent.
3. **Multiplayer**: supports 2 to 4 players.
4. **Encoder independent**: actions are written as human-readable strings (USI notation) and do not depend on any particular ActionEncoder.
5. **Extensible**: the `option` command lets engines expose their own parameters.

---

## 2. Gem and colour symbols

| Symbol | Gem | English name | GemType |
|------|------|------|---------|
| `W` | Diamond (white) | White / Diamond | `DIAMOND = 0` |
| `U` | Sapphire (blue) | Blue / Sapphire | `SAPPHIRE = 1` |
| `G` | Emerald (green) | Green / Emerald | `EMERALD = 2` |
| `R` | Ruby (red) | Red / Ruby | `RUBY = 3` |
| `K` | Onyx (black) | Black / Onyx | `ONYX = 4` |
| `D` | Gold | Gold | `GOLD = 5` |

> [!NOTE]
> Blue is `U` because `B` could be confused with black (Black).
> Black is `K` to avoid `B`. This follows the shogi USI habit of using `b/w` for the two sides, and avoids the clash.

---

## 3. Action notation (USI Move Notation)

Every action is written as **one line of text**.
Each element is a single word without hyphens `-`, or sub-parts separated by `+`.

### 3.1 Take gems

```
take:<colors>[/return:<ret_colors>]
```

- `<colors>`: the colours to take (for example `WUG`, `RR`)
  - three different colours: `take:WUG`
  - two of the same colour: `take:RR`
  - two or fewer when the bank runs short: `take:WU`, `take:W`
- `/return:<ret_colors>`: tokens returned when the player goes over 10 (optional)
  - list each colour: `return:WRD` (returns one W, one R and one D)
  - several of one colour: `return:WW` (returns two W)

**Examples:**
```
take:WUG                     → take one white, one blue and one green
take:RR                      → take two red
take:WUG/return:KK           → take white, blue and green, return two black
take:RR/return:D             → take two red, return one gold
```

### 3.2 Reserve a card

```
reserve:C<card_id>
reserve:L<level>
```

- `C<card_id>`: a face-up card (card ID 0-89).
- `L<level>`: reserve from a deck (level 1-3).
- A reservation never carries a return. If the player reaches 11 tokens, the same player looks at the
  replacement face-up card or the drawn card and then returns one token with the next move `return:<C>`
  ([3.5](#35-return-after-a-reservation)). Since USI 1.3 (2026-10-18) this also applies to face-up reservations.

**Examples:**
```
reserve:C42                  → reserve card 42 (and take a gold token)
reserve:L2                   → reserve from the level 2 deck
reserve:C10 return:U         → reserve card 10, then return one blue with the next move (two moves)
reserve:L2 return:W          → reserve from the level 2 deck, then return one white with the next move (two moves)
```

### 3.3 Purchase a card

```
buy:C<card_id>[/gold:<gold_assignment>]
```

- `C<card_id>`: the ID of the card to buy (face up or from the player's reserved cards)
- `/gold:<gold_assignment>`: how gold tokens are used (if omitted, the minimum amount of gold is used)
  - list how many gold tokens stand in for each colour, as colour and count
  - example: `gold:W1R2` (one gold for white, two gold for red)

**Examples:**
```
buy:C3                       → buy card 3 (gold use is decided automatically, minimum gold)
buy:C71/gold:W2U1            → buy card 71, two gold for white and one for blue
buy:C0                       → buy card 0 (the same form is used when the card is free)
```

> [!IMPORTANT]
> If `/gold:` is omitted, the engine treats the purchase as using the minimum gold (the least gold that covers the shortfall in each colour).
> When the GUI lets the player choose a payment pattern, it must add `/gold:` explicitly.

### 3.4 Noble visit

```
noble:N<noble_id>
```

**Examples:**
```
noble:N0                     → take noble 0
noble:N7                     → take noble 7
```

> [!NOTE]
> A noble visit happens automatically after a purchase, but when several nobles qualify the player has to choose one.
> The engine may return the purchase and the noble on the same line, as in `bestmove buy:C42 noble:N3`.

### 3.5 Return after a reservation

```
return:<C>
```

- `<C>`: one colour letter to return (one of `W` `U` `G` `R` `K` `D`). A single move always returns exactly one token.
- Legal only in the return phase right after a reservation (face up or from a deck) brought the player to 11 tokens. The turn stays with the player who reserved.
- After the return, nobles are checked and the turn ends (the order is "return, then noble").

The canonical form of a reservation is two moves: `reserve:L2` → `return:W`, or `reserve:C10` → `return:U`.
For input only, csplendor also accepts the old one-move form `reserve:L2/return:W` and `reserve:C10/return:U`
(exactly one return colour) and expands it into two moves (`csplendor.api.usi_resolver.expand_usi_move`).
Replaying `position ... moves ...` (`usi_kifu`) expands it. Loading KIFU (`parse_kifu_text`) returns the moves as
written, so the replaying caller expands them with `expand_usi_move`. Passing `reserve:.../return:...` to legal move matching
(`find_legal_action_index_by_usi`) without expanding it is rejected with `reservation returns are a separate ply`.
Output is always the canonical two moves.

### 3.6 Pass

```
pass
```

Allowed only when there is no legal move.
`csplendor` declares a draw as soon as it confirms that neither player has a normal legal move,
which prevents endless passing back and forth.

A game is also drawn by repetition when the same position (the complete state, including tokens, the side to move
and a pending return) appears for the fourth time in the game (the occurrences need not be consecutive).
Both kinds of draw are reported with `gameover draw`.

### 3.7 Notation BNF (simplified)

```bnf
<move>        ::= <take> | <reserve> | <buy> | <noble> | <return> | "pass"
<take>        ::= "take:" <colors> [ "/return:" <ret> ]
<reserve>     ::= "reserve:" "C" <card_id> | "reserve:" "L" <level>
<return>      ::= "return:" <color>
<buy>         ::= "buy:" <card_ref> [ "/gold:" <gold_assign> ] [ " " <noble> ]
<noble>       ::= "noble:" "N" <noble_id>
<card_ref>    ::= "C" <card_id>
<colors>      ::= <color>+
<ret>         ::= <color>+
<gold_assign> ::= ( <color> <digit> )+
<color>       ::= "W" | "U" | "G" | "R" | "K" | "D"
<card_id>     ::= [0-9]+           ; 0-89
<noble_id>    ::= [0-9]+           ; 0-11
<level>       ::= "1" | "2" | "3"
<digit>       ::= [0-9]
```

---

## 4. Position notation (Splendor Position Notation: SPN)

A text notation for the complete state of a position, the counterpart of SFEN in shogi.

### 4.1 Format

```
<bank> | <visible> | <decks> | <nobles> | <player1> | <player2> [| <player3> | <player4>] <current_player>
```

Sections are separated by a pipe `|`; elements within a section are separated by spaces.

### 4.2 Sections

#### Bank (gems in the bank)
```
bank:W<n>U<n>G<n>R<n>K<n>D<n>
```
Example: `bank:W4U4G4R4K4D5`

#### Visible Cards (face-up cards)
```
visible:L1[<id>,<id>,<id>,<id>]L2[<id>,<id>,<id>,<id>]L3[<id>,<id>,<id>,<id>]
```
An empty slot is written as `-`.
Example: `visible:L1[0,8,16,24]L2[40,46,52,58]L3[70,74,78,82]`

#### Decks (cards left in each deck)
```
decks:<n1>,<n2>,<n3>
```
Example: `decks:36,26,16` (36 cards in level 1, 26 in level 2 and 16 in level 3)

#### Nobles (nobles on the table)
```
nobles:[<id>,<id>,<id>]
```
Example: `nobles:[0,3,7]`

#### Player State (each player)
```
P<n>:gems:W<n>U<n>G<n>R<n>K<n>D<n>;bonuses:W<n>U<n>G<n>R<n>K<n>;points:<n>;reserved:[<id>,...];bought:[<id>,...]
```
- `gems`: gems held
- `bonuses`: bonuses (permanent gems from purchased cards)
- `points`: current prestige points
- `reserved`: reserved card IDs (a hidden card reserved from a deck is written `?L<level>`)
- `bought`: purchased card IDs

Example:
```
P0:gems:W1U2G0R0K1D0;bonuses:W0U1G0R0K0;points:0;reserved:[42,?L3];bought:[1]
```

SPN has no field for the return phase. csplendor's `spn_to_game` restores a position in which the player to move
holds more than 10 tokens as the return phase right after a reservation (`waiting_return`).

#### Current Player
The number of the player to move comes last: `0`, `1`, `2`, `3`

### 4.3 Complete SPN example

```
bank:W3U2G4R4K3D5 | visible:L1[0,8,16,24]L2[40,46,52,58]L3[70,74,78,82] | decks:36,26,16 | nobles:[0,3,7] | P0:gems:W1U2G0R0K1D0;bonuses:W0U1G0R0K0;points:0;reserved:[];bought:[1] | P1:gems:W0U0G0R0K0D0;bonuses:W0U0G0R0K0;points:0;reserved:[];bought:[] 0
```

### 4.4 Initial position

The counterpart of `startpos` in shogi. The number of players is given as an argument.

```
position startpos <num_players>
```

The cards are laid out at random, so the concrete SPN of the initial position differs every time.
The GUI specifies a seed or a concrete SPN.

---

## 5. Protocol commands

### 5.1 GUI → engine

| Command | Description |
|----------|------|
| `usi` | Start USI mode. The engine answers with `id`, `option` and `usiok`. |
| `isready` | Readiness check. The engine answers `readyok` once it has finished initialising. |
| `setoption name <id> [value <x>]` | Set an engine parameter. |
| `usinewgame` | Start a new game. The engine resets its internal state. |
| `position <spn or startpos> [moves <m1> ... <mk>]` | Set the position, as an SPN or as `startpos` plus moves. |
| `go [options]` | Start thinking. Options set time limits and the like. |
| `stop` | Stop thinking. The engine returns `bestmove` at once. |
| `gameover [win\|lose\|draw]` | Game over notification. |
| `quit` | Quit the engine. |

### 5.2 Engine → GUI

| Command | Description |
|----------|------|
| `id name <engine_name>` | Engine name. |
| `id author <author_name>` | Author name. |
| `option name <id> type <type> [default <x>] [min <x>] [max <x>]` | Declares a configurable parameter. |
| `usiok` | USI mode initialised. |
| `readyok` | Ready. |
| `bestmove <move> [ponder <move>]` | Best move. `ponder` is the expected reply. |
| `info <key> <value> ...` | Search information (evaluation, principal variation, node count and so on). |

---

## 6. Communication flow

### 6.1 Initialisation

```
GUI → Engine:  usi
Engine → GUI:  id name Genbu v2.0
Engine → GUI:  id author Kuboyu
Engine → GUI:  option name NumMCTSSims type spin default 1600 min 1 max 100000
Engine → GUI:  option name CPUCT type string default 2.5
Engine → GUI:  option name InferenceDevice type combo default cpu var cpu var cuda
Engine → GUI:  option name Temperature type string default 0.0
Engine → GUI:  option name NumThreads type spin default 1 min 1 max 128
Engine → GUI:  usiok
```

### 6.2 A game

```
GUI → Engine:  isready
Engine → GUI:  readyok

GUI → Engine:  usinewgame
GUI → Engine:  position bank:W4U4G4R4K4D5 | visible:L1[0,8,16,24]... | ... 0
GUI → Engine:  go time 30000
Engine → GUI:  info depth 12 nodes 1600 score cp 0.35 pv take:WUG buy:C42
Engine → GUI:  bestmove take:WUG

GUI → Engine:  position <updated_spn> 1
GUI → Engine:  go time 30000
Engine → GUI:  bestmove buy:C8/gold:R1

...

GUI → Engine:  gameover win
GUI → Engine:  quit
```

### 6.3 Ponder

```
GUI → Engine:  go ponder
Engine → GUI:  (keeps thinking and waits for the GUI's next command)

GUI → Engine:  ponderhit          (the expected move was played; keep thinking)
           or
GUI → Engine:  stop               (the expected move was not played; stop thinking)
Engine → GUI:  bestmove <move>
```

---

## 7. Options of the `go` command

```
go [time <ms>] [nodes <n>] [depth <d>] [infinite] [ponder]
```

| Option | Description |
|------------|------|
| `time <ms>` | Time available (milliseconds). The engine returns `bestmove` within this time. |
| `nodes <n>` | Upper limit on search nodes, used as the number of MCTS simulations. |
| `depth <d>` | Upper limit on search depth. |
| `infinite` | Think without limit until `stop` arrives. |
| `ponder` | Ponder mode. |
| `movetime <ms>` | Maximum thinking time for one move. |

---

## 8. The `info` command

While thinking, the engine may send information with `info` at any time.

```
info depth <d> nodes <n> time <ms> score cp <v> pv <m1> <m2> ...
info string <any text>
```

| Key | Description |
|------|------|
| `depth` | Current search depth. |
| `nodes` | Number of search nodes. |
| `time` | Elapsed thinking time (milliseconds). |
| `score cp <v>` | Evaluation (win rate expressed like centipawns: v ∈ [-10000, 10000]). |
| `score winrate <v>` | Win rate (0.0 to 1.0). |
| `pv <moves>` | Principal variation, as moves separated by spaces. |
| `string` | Free text (for debugging). |
| `multipv <k>` | Multi-PV (principal variations of the top k moves). |

---

## 9. Recommended `option` parameters

For compatibility between engines, the following parameter names are the standard.

| name | type | Description | Example default |
|------|------|------|-------------|
| `NumMCTSSims` | spin | Number of MCTS simulations | 1600 |
| `CPUCT` | string | MCTS exploration constant | 2.5 |
| `Temperature` | string | Action selection temperature (0.0 = greedy) | 0.0 |
| `InferenceDevice` | combo | Inference device | cpu / cuda |
| `NumThreads` | spin | Number of search threads | 1 |
| `ModelPath` | string | Model file path | — |
| `USI_Ponder` | check | Enable or disable pondering | false |

---

## 10. Card ID and noble ID reference

### 10.1 Card IDs (0-89)

| ID range | Level | Bonus colour | Count |
|---------|--------|------------|------|
| 0-7 | 1 | Sapphire (U) | 8 |
| 8-15 | 1 | Ruby (R) | 8 |
| 16-23 | 1 | Onyx (K) | 8 |
| 24-31 | 1 | Diamond (W) | 8 |
| 32-39 | 1 | Emerald (G) | 8 |
| 40-45 | 2 | Sapphire (U) | 6 |
| 46-51 | 2 | Ruby (R) | 6 |
| 52-57 | 2 | Onyx (K) | 6 |
| 58-63 | 2 | Diamond (W) | 6 |
| 64-69 | 2 | Emerald (G) | 6 |
| 70-73 | 3 | Sapphire (U) | 4 |
| 74-77 | 3 | Ruby (R) | 4 |
| 78-81 | 3 | Onyx (K) | 4 |
| 82-85 | 3 | Diamond (W) | 4 |
| 86-89 | 3 | Emerald (G) | 4 |

### 10.2 Noble IDs (0-11)

| ID | Required bonuses | Points |
|----|------------|------|
| 0 | G4 R4 | 3 |
| 1 | R4 K4 | 3 |
| 2 | U4 G4 | 3 |
| 3 | W4 K4 | 3 |
| 4 | W4 U4 | 3 |
| 5 | W4 R4 | 3 |
| 6 | W3 R3 K3 | 3 |
| 7 | W3 U3 G3 | 3 |
| 8 | G3 R3 K3 | 3 |
| 9 | U3 G3 R3 | 3 |
| 10 | W3 U3 K3 | 3 |
| 11 | U3 G3 K3 | 3 |

---

## 11. Implementation guidelines

### 11.1 For engine developers

1. **Minimal implementation**: implementing the six commands `usi`, `isready`, `position`, `go`, `bestmove` and `quit` is enough to play.
2. **Parsing action strings**: the engine only needs to recognise six kinds: `take:`, `reserve:`, `buy:`, `noble:`, `return:` and `pass`. In a return-phase position, it returns `bestmove return:<C>`.
3. **SPN parser**: build the internal position from the SPN received with the `position` command.
4. **Default when `/gold:` is omitted**: decide automatically with the minimum gold (equivalent to csplendor's `_compute_gold_as`).
5. **`info` is optional**: sending search information is optional, but useful for visualisation in the GUI.

### 11.2 For GUI developers

1. **Engine process management**: start the engine as a child process and connect to it with pipes on stdin/stdout.
2. **SPN generation**: on every turn, build an SPN string from the game state and send it with the `position` command.
3. **Time management**: set the thinking time with `go time <ms>` and send `stop` on timeout.
4. **Games between several engines**: assign a different engine to each player; the GUI asks each in turn to think with `position` + `go`.

### 11.3 For game servers

```mermaid
sequenceDiagram
    participant S as Server/GUI
    participant E1 as Engine (P0)
    participant E2 as Engine (P1)

    S->>E1: usi
    E1->>S: id name Genbu / usiok
    S->>E2: usi
    E2->>S: id name DeepSets / usiok

    S->>E1: isready
    E1->>S: readyok
    S->>E2: isready
    E2->>S: readyok

    S->>E1: usinewgame
    S->>E2: usinewgame

    loop Each Turn
        S->>E1: position <spn> 0
        S->>E1: go time 30000
        E1->>S: bestmove take:WUG
        Note over S: Apply move, update board
        S->>E2: position <spn> 1
        S->>E2: go time 30000
        E2->>S: bestmove buy:C42
        Note over S: Apply move, update board
    end

    S->>E1: gameover lose
    S->>E2: gameover win
    S->>E1: quit
    S->>E2: quit
```

---

## 12. Correspondence with shogi USI

| Shogi USI | USI | Notes |
|----------|-------------|------|
| SFEN | SPN | Position notation |
| `position startpos` | `position startpos 2` | Gives the number of players |
| `position sfen ...` | `position <spn>` | Position given as an SPN string |
| `7g7f` (move notation) | `take:WUG`, `buy:C42` | Action notation |
| `resign` | Resignation in the GUI (by a human). The record says `Result: P<opponent>_WIN RESIGN` (KIFU.md §6) | Engines do not resign (there is no `bestmove resign`) |
| `%KACHI` (entering-king declaration win) | (none) | No counterpart |
| `btime/wtime` | `time` | One time allowance shared by the players |

---

## 13. Future extensions (reserved)

| Extension | Description | Priority |
|------|------|--------|
| `analyze` | Analysis mode (evaluate a position outside a game) | Medium |
| `perft` | Performance test (measures legal move generation speed) | Low |
| `multipv` | Output several candidate moves at once | Medium |
| `book` | Opening book database | Low |
| `eval` | Send the raw evaluation (NN output) | Medium |
| `policy` | Send the NN policy distribution (for distillation and analysis) | High |
| `nnue` | NNUE-format evaluation functions | Low |

---

## Appendix A: Full game log example

```
[Server]  usi
[Genbu]   id name Genbu v2.0
[Genbu]   id author Kuboyu
[Genbu]   option name NumMCTSSims type spin default 1600 min 1 max 100000
[Genbu]   usiok

[Server]  setoption name NumMCTSSims value 800
[Server]  isready
[Genbu]   readyok

[Server]  usinewgame
[Server]  position bank:W4U4G4R4K4D5 | visible:L1[2,11,18,27]L2[41,49,53,60]L3[71,75,79,84] | decks:36,24,12 | nobles:[1,5,9] | P0:gems:W0U0G0R0K0D0;bonuses:W0U0G0R0K0;points:0;reserved:[];bought:[] | P1:gems:W0U0G0R0K0D0;bonuses:W0U0G0R0K0;points:0;reserved:[];bought:[] 0
[Server]  go time 30000
[Genbu]   info depth 1 nodes 800 time 2341 score winrate 0.52 pv take:WUG take:RKG buy:C27
[Genbu]   bestmove take:WUG

[Server]  position bank:W3U3G3R4K4D5 | visible:L1[2,11,18,27]L2[41,49,53,60]L3[71,75,79,84] | decks:36,24,12 | nobles:[1,5,9] | P0:gems:W1U1G1R0K0D0;bonuses:W0U0G0R0K0;points:0;reserved:[];bought:[] | P1:gems:W0U0G0R0K0D0;bonuses:W0U0G0R0K0;points:0;reserved:[];bought:[] 1
[Server]  go time 30000
[Genbu]   bestmove take:RKG

[Server]  position ... 0
[Server]  go time 30000
[Genbu]   bestmove buy:C27
[Server]  position ... 1
[Server]  go time 30000
[Genbu]   bestmove reserve:C71

...

[Server]  gameover win
[Server]  quit
```
