# Forwarder NPDM (fourth CPU core)

`dusklight_forwarder.json` is adapted, with ChanseyIsTheBest's permission, from banjo-nx's `banjo_forwarder.json`
(ChanseyIsTheBest). The only changes are the name and the program id. It allows CPU cores 0-3.

`dusklight.npdm` is built from it with `npdmtool dusklight_forwarder.json dusklight.npdm`.
`platforms/switch/tools/make_forwarder_npdm.py` turns it into `src/dusk/forwarder_npdm.inc`.

When the game runs from a forwarder, `src/dusk/four_cores.cpp` writes the NPDM with that forwarder's program id to
`sdmc:/atmosphere/contents/<id>/exefs/main.npdm`. From the next launch Atmosphère gives the game all four cores.
An NRO started from hbmenu keeps three cores.
