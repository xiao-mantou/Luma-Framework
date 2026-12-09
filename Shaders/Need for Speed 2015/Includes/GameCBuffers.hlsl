#ifndef LUMA_GAME_CB_STRUCTS
#define LUMA_GAME_CB_STRUCTS

#ifdef __cplusplus
#include "../../../Source/Core/includes/shader_types.h"
#endif

namespace CB
{
   struct LumaGameSettings
   {
      float BloomStrength;
      float VignetteStrength;
      float FilmGrainStrength;
      float ShoulderStart;
      float ChromaticAberrationStrength;
      float LensDistortionStrength;
      float ScreenDistortionStrength;
   };

   struct LumaGameData
   {
      float Dummy;
   };
}

#endif
