#pragma once
// aleks2 (renut.9): the fourth CPU core. A homebrew NRO gets cores 0-2; a forwarder (an installed title that starts
// the NRO, such as the one Sphaira's "Install Forwarder" makes) gets what its NPDM grants. At start-up, when running
// from a forwarder, the game writes an NPDM granting CPU 0-3 to sdmc:/atmosphere/contents/<id>/exefs/main.npdm
// (Atmosphere's ExeFS file replacement); the forwarder's next launch owns core 3, and the FIFO worker moves there
// (frame_telemetry.cpp apply_renut_lab). Never under title takeover (a retail game's id) or from the homebrew menu.
// The idea and the NPDM come from Chansey's renut_nx_ultimate_base (used with his permission); this code is ours.
#include <string>

namespace dusk::four_cores {

/// On by default; off removes the NPDM this game wrote (only a byte-identical one), three cores from the next launch.
bool enabled();
void set_enabled(bool on);

/// Writes, keeps or removes the forwarder NPDM. Call once at start-up (SD mounted).
void ensure();

/// The process's core mask (0x7 from the homebrew menu, 0xF from a forwarder with our NPDM).
unsigned process_mask();

/// One line for the log and the settings page.
std::string status();

}  // namespace dusk::four_cores
