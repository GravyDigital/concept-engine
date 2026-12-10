/**************************************************************************/
/*  concept_theme_defaults.h                                              */
/**************************************************************************/
/* Concept Engine: the editor's "Default" colour preset (Obsidian +       */
/* Vermilion), in one place. EditorSettings uses it for the defaults of   */
/* the interface/theme settings, EditorThemeManager for the Default       */
/* preset; the two must match, or the settings dialog shows a theme that  */
/* isn't the one drawn.                                                   */
/**************************************************************************/

#pragma once

#include "core/math/color.h"

namespace ConceptThemeDefaults {

inline constexpr Color ACCENT_COLOR = Color(0.941, 0.353, 0.275); // #F05A46, the vermilion-coral of the logo.
inline constexpr Color BASE_COLOR = Color(0.106, 0.125, 0.149); // #1B2026, obsidian charcoal.
inline constexpr float CONTRAST = 0.28;
inline constexpr float ICON_SATURATION = 1.6;

} // namespace ConceptThemeDefaults
