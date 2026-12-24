<div align="center">

🌐 [English](README.md) · **Español**

</div>

# No One Left

**Cooperativo para dos jugadores en la Historia de *The Last of Us Part II Remastered* (PC).**
Una persona juega con Ellie y es la anfitriona; la otra se une desde su propia PC y es Dina. Cada una ve a la otra moverse,
apuntar, disparar y pelear dentro de su partida, por red local o por una VPN.

> **Fork de [Awperati/tlou2-coop](https://github.com/Awperati/tlou2-coop).** La base del mod (cargador, red, puente con el juego)
> es de Awperati. Este fork la continúa con foco en Ellie + Dina y en que las dos PC vean lo mismo.

| | |
|---|---|
| **Versión** | 8.1 (24/12/2026) |
| **Estado** | Experimental. Se juega de a dos, con fallos |
| **Juego** | The Last of Us Part II Remastered, Windows, parche 1.6 (ejecutable `687DF976`) |
| **Jugadores** | 2, cada uno con su copia del juego |
| **Probado en** | Capitol Hill (Seattle, día 1). Solo capítulos donde la compañera es Dina |
| **Descarga** | [Mod completo 8.1](downloads/No-One-Left-v8.1.zip) · [solo el parche](downloads/No-One-Left-v8.1-patch.zip) |

## Progreso

**✅ Visto en partidas reales entre dos PC**

- Conexión, reconexión y aparición del compañero.
- Movimiento fluido, sin teletransportes a la vista.
- Mochila: apertura, espera y cierre visibles en las dos PC.
- Cambio de arma, apuntado en cualquier dirección y disparos.
- Lanzables: tiro rápido y apuntado, al mismo lugar.
- Agarre de un enemigo y disparos mientras se lo sostiene (visto en la PC del compañero en la 8; después el juego se cerró).

**🧪 Programado, falta confirmarlo de a dos**

- Que el juego ya no se cierre después de un agarre (lo que corrige la 8.1).
- Eliminación en sigilo completa y golpes que conectan en el enemigo que ve el otro.
- Vendaje visible, esquives y quemaduras del compañero.
- Puertas que se abren en las dos PC.
- Cuerpos en el mismo lugar. Algunos los borra el propio juego, también en la PC de quien los mató.

**⛔ Todavía no**

- Objetos: lo que junta uno no desaparece para el otro.
- La Dina de la historia sigue apareciendo además del compañero.
- Los enemigos piensan por separado en cada PC y el mod los acomoda: pueden dar saltos cortos.
- Capítulos sin Dina, otros acompañantes, escenas y reinicios de a dos: sin comprobar.

El detalle de cada versión está en los [cambios](docs/CHANGELOG.es.md).

## Instalación

Los dos hacen lo mismo, cada uno en su PC y con el juego cerrado.

1. **Copia de seguridad:** guarden una copia de sus partidas. El compañero puede saltar de sección para alcanzar al anfitrión.
2. Bajen [No-One-Left-v8.1.zip](downloads/No-One-Left-v8.1.zip) y descomprímanlo.
3. Copien la carpeta `tlou2-coop` junto a `tlou-ii.exe`:
   - quien juega con Ellie, la de `1-HOST-ELLIE`;
   - quien juega con Dina, la de `2-PARTNER-DINA`.
4. Si no están en la misma casa, conéctense a la misma VPN (Radmin VPN, ZeroTier o Tailscale).

**¿Ya tenían el mod?** Alcanza con [el parche](downloads/No-One-Left-v8.1-patch.zip): reemplacen `coop.dll` dentro de `tlou2-coop`. El `coop.ini` no se toca.
Las dos PC tienen que tener la misma versión.

## Cómo jugar

1. Abran el juego normalmente, **no** como administrador, en ventana o sin bordes.
2. Abran `tlou2-coop\coop_launcher.exe` y déjenlo abierto. Tiene que decir `attached`.
3. Si Windows pregunta, permitan el juego en redes privadas. El anfitrión usa el puerto UDP 47820.
4. El anfitrión carga su partida y el compañero carga el mismo capítulo, lo más cerca posible.
5. El otro aparece solo a los pocos segundos.

Mantengan el juego al frente: detrás de otra ventana, el compañero no se mueve bien.

| Tecla | Qué hace |
|---|---|
| Mantener `T` (o *Back* en el mando) | Ir junto al compañero |
| `F9` | Ir a la sección del compañero |

Si el compañero no encuentra al anfitrión, escribe su IP una sola vez en `tlou2-coop\coop.ini`, en `HostAddress`. Después el mod la recuerda.

## Si algo falla

| Problema | Qué probar en `coop.ini` (los dos) |
|---|---|
| Se cierra cuando aparece el compañero | `FastStart = false` |
| Se cierra al abrir una puerta | `Doors = false` |
| Se cierra al disparar | `ExactShots = false` |
| Se cierra al pelear los dos contra el mismo enemigo | `ShowPartnerHits = false` |
| El compañero corre mal | `Sprint = false` |
| No quiero que me queme su molotov | `FriendlyFlames = false` |

Para informar un fallo sirven los `tlou2-coop.log` de **las dos** PC (están junto a `tlou-ii.exe`), la hora y qué estaban haciendo.
Los registros incluyen direcciones de red: no los publiquen.

**Desinstalar:** con el juego cerrado, borren la carpeta `tlou2-coop`.

## Compilar

- **Windows:** `build.cmd`, con Visual Studio 2022 Build Tools (C++).
- **Linux:** `LLVM_MINGW=/ruta/a/llvm-mingw tools/build-win64-llvm.sh`. Así se compilan las versiones publicadas.
- Para jugar usen los `coop.ini` y `offsets.ini` de `config/two-pcs`: los de `config` traen apagadas partes del cooperativo.

En la 8.1 pasan los 42 programas de prueba, con 2508 comprobaciones en el principal. Prueban la lógica y la red, no el juego.

| Carpeta | Contenido |
|---|---|
| `src/core` | Lógica sin el juego: red, movimiento, combate, lanzables, mochila |
| `src/mod` | `coop.dll`: conexión con el juego |
| `src/launcher`, `src/loader` | Lo que carga el mod |
| `config` | Configuración |
| `tests`, `tools` | Pruebas, simulador de red y herramientas |
| `docs` | Cambios, notas técnicas y documentos del proyecto original |
| `downloads` | El mod listo para instalar |

## Licencia y créditos

- Proyecto original: **[tlou2-coop](https://github.com/Awperati/tlou2-coop)**, Copyright (C) 2026 Awperati.
- Este fork modifica ese código desde diciembre de 2026 y se distribuye, como el original, bajo la
  **[GNU GPL v3.0](LICENSE)**. Quien lo redistribuya tiene que mantener el código abierto y estos avisos.

Mod de aficionados, sin relación con Naughty Dog ni con Sony. No incluye archivos del juego: cada jugador necesita su copia.
