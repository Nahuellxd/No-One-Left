🌐 [English](SOLO.md) · **Español**

# Probar en solitario

Una sola persona puede probar casi todo el mod: una Dina de prueba, manejada por el mod, hace lo que haría un segundo jugador. No
reemplaza a la segunda PC ni a la red. [Volver al README](../README.es.md)

1. Usar la carpeta `1-HOST-ELLIE` y cargar una partida en un capítulo con Dina, sin nadie conectado.
2. Abrir la consola con `F8`, escribir un comando, pulsar Enter y cerrarla con `F8`.
3. Seguir los mensajes en pantalla.

| Comando | Qué hace |
|---|---|
| `dina` | La prueba corta: ella repite una acción tras otra |
| `dina pelea` | Solo los pasos de pelea. Tiene que haber enemigos cerca |
| `dina larga` | Se juega normal 10 minutos y ella hace lo que uno hizo un momento antes |
| `dina cambio` | Una sola Dina: la de prueba ocupa el lugar de la de la historia. El mismo comando lo apaga |
| `dina ayuda` | La de prueba hace la escena de ayudar a trepar |
| `dina copia` / `dina copia off` | Prende o apaga la copia exacta de animaciones |
| `dina objeto` / `dina objeto off` | Ella repite lo que uno agarra |
| `dina cajon`, `dina taquilla` | Ella abre el cajón o la taquilla cerrada que hay al lado. Necesita `dina objeto` |
| `dina vidrio` / `dina vidrio off` | Ella rompe un vidrio después de uno |
| `dina derribo` | Ensayo: cae ella y la levantás, después al revés |
| `dina derribo ya` | Sin ensayo: si los enemigos te derriban, ella viene a levantarte |
| `dina derribo off` | Apaga la prueba de abatido |
| `dina red`, `dina red mala`, `dina red off` | Simula una conexión normal o mala con ella |
| `dina parar` | Termina la prueba |
| `soltar` | Suelta la cámara si queda fija. Todavía sin probar |

Lo que pasó queda escrito en `tlou2-coop.log`, junto a `tlou-ii.exe`.
