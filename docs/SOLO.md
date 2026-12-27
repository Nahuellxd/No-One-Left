🌐 **English** · [Español](SOLO.es.md)

# Testing alone

One person can try most of the mod: a stand-in Dina, driven by the mod, does what a second player would do. It replaces neither the
second PC nor the network. [Back to the README](../README.md)

1. Use the `1-HOST-ELLIE` folder and load a save in a chapter with Dina, with nobody connected.
2. Press `F8` for the console, type a command, press Enter and close the console with `F8`.
3. Follow the messages on screen. They are in Spanish, like the commands.

| Command | What it does |
|---|---|
| `dina` | The short test: she repeats one action after another |
| `dina pelea` | Only the fighting steps. Have enemies nearby |
| `dina larga` | Play normally for 10 minutes; she does what you did a moment before |
| `dina cambio` | One single Dina: the stand-in takes the story Dina's place. The same command turns it off |
| `dina ayuda` | The stand-in does the boosting scene |
| `dina copia` / `dina copia off` | Exact animation copy on or off |
| `dina objeto` / `dina objeto off` | She repeats what you pick up |
| `dina cajon`, `dina taquilla` | She opens the closed drawer or locker next to you. Needs `dina objeto` |
| `dina vidrio` / `dina vidrio off` | She breaks glass after you do |
| `dina derribo` | Rehearsal: she falls and you pick her up, then the other way round |
| `dina derribo ya` | No rehearsal: if enemies knock you down, she comes to help |
| `dina derribo off` | Turns the downed test off |
| `dina red`, `dina red mala`, `dina red off` | Pretends a normal or bad connection between you and her |
| `dina parar` | Stops the test |
| `soltar` | Frees the camera if it stays fixed. Not tested yet |

What happened is written to `tlou2-coop.log`, next to `tlou-ii.exe`.
