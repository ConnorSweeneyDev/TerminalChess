# TerminalChess
A terminal client for [Lichess](https://lichess.org) with [Stockfish](https://stockfishchess.org) built in.

https://github.com/user-attachments/assets/94d041a7-c8ec-4561-8892-71604c91a38e

## Requirements
- Windows, with an environment that has access to `cl`, `link` and `lib`. Linux is configured but untested.
- A CPU with AVX2 support.
- A Lichess account. The first launch asks for a personal access token, opens the page that creates it, and saves it for
  the current user in `%APPDATA%\terminal-chess\token`. To replace it, press Ctrl+I and then Backspace. Only analysis
  and the built-in Stockfish work without one.

## Build
This project uses [CSBuild](https://github.com/ConnorSweeneyDev/CSBuild). Run `csb\script\build.bat`, then
`csb\script\run.bat`. The result is a single executable at `build\release\TerminalChess.exe`.

## Usage
Type moves in algebraic notation, such as `d4`, `Nf3`, `O-O` or `e8=Q`. A move is played as soon as nothing else could
be meant, otherwise press Enter. The `x`, `=`, `+` and `-` are optional, but pieces need their capital, as `b` is always
a pawn and `B` a bishop. Left, Right, Home and End step through the moves.

| Key | Action |
| --- | --- |
| Ctrl+I | Show the account: results, ratings and other statistics. Enter shows those of the next speed, Backspace replaces the access token |
| Ctrl+G | Choose a game to show, with those still being played at the top. Backspace copies a link to the selected game |
| Ctrl+L | Find an opponent, challenge a user, invite someone with a link, or answer a challenge |
| Ctrl+P | Solve puzzles |
| Ctrl+C | Play against the computer |
| Ctrl+A | Analyse all moves that have been played so far |
| Ctrl+E | Toggle the live engine, which shows the best lines on the current board |
| Ctrl+B | Go back to an empty analysis board; a game being played goes on, and can be opened again with Ctrl+G |
| Ctrl+F | Flip the board |
| Ctrl+D | Offer or accept a draw during a live game |
| Ctrl+R | Resign during a game, abort before both sides have moved, or ask for or accept a rematch when a game is over |
| Ctrl+T | Talk to the opponent of the game on the board, also after it has finished |
| Ctrl+Q | Quit |

The bottom of the screen lists the keys that can be used at the moment, all of which also work while a panel is open.
Panels close with Esc or the key that opened them. When an opponent has left for long enough, Enter claims the win.

There is a `*` after Games when there are ongoing games other than the one on the board, and after Live when there are
challenges to answer. After Talk it means that there are messages to read, and new ones also appear below the board.

The analysis of a game spends between 0.25 and 300 seconds on each move, where longer is more accurate. It shows the
accuracy, average centipawn loss and bad moves of both players, and marks inaccuracies (`?!`), mistakes (`?`) and
blunders (`??`) in the list of moves and on the board. It runs locally with the formulas of Lichess, although the
results differ slightly as the evaluations are not the same. Closing its panel lets it continue in the background.

Lichess only pairs apps with strangers for games of 8 minutes or longer, and lets them play invited games of 3 minutes
or longer, counting 40 seconds per second of increment. The time control and mode start out as those of the last game
that could have been started from here, or 10+5 rated if there is none.

A rematch has the same settings as the game on the board, with the sides swapped. The opponent gets a challenge, or if
they have already sent one for a rematch, it is accepted. If both ask at the same time, the game starts by itself.
Anonymous opponents cannot be challenged, so there is a link to send to them instead. Games that are too fast for apps
cannot be rematched.

Puzzles come from Lichess, and update the puzzle rating of the account unless they are casual. As over there, only the
first attempt counts. Ctrl+R twice gives up and shows the solution, and Enter continues with the next puzzle.

The computer is either that of Lichess, with a level from 1 to 8, or the built-in Stockfish, with an Elo from 1320 to
3190 or at full strength. Games against the former have no clock, are saved to the account and can be opened again with
Ctrl+G. Those against the latter are not saved, so showing something else on the board ends them.

Lichess does not show apps what anonymous players write, so they can only be written to. Games against the computer and
those that are too fast for apps have no chat here.

Quitting does not resign a game. It withdraws a challenge to a user, but an invite link keeps working, so a game can
start while the app is closed. To prevent that, withdraw the link with Backspace in the Ctrl+L panel first.

## Licensing
Stockfish is licensed under the GPLv3, which applies to any distributed build of this program.
