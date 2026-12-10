#include "./Includes/GameCBuffers.hlsl"
#include "../Includes/Common.hlsl"
#include "../Includes/Color.hlsl"
#include "../Includes/DICE.hlsl"

#define injectedData LumaSettings.GameSettings
#define fxBloom BloomStrength
#define fxVignette VignetteStrength
#define fxFilmGrain FilmGrainStrength

namespace renodx
{
   namespace color
   {
      namespace srgb
      {
         float3 EncodeSafe(float3 color)
         {
            return linear_to_sRGB_gamma(color, GCT_MIRROR);
         }
         float3 DecodeSafe(float3 color)
         {
            return gamma_sRGB_to_linear(color, GCT_MIRROR);
         }
      }
      namespace y
      {
         namespace from
         {
            float BT709(float3 color)
            {
               return GetLuminance(color);
            }
         }
      }
   }
}

float3 PostToneMapScale(float3 color)
{
   float scale = (LumaSettings.UIPaperWhiteNits > 0.f) ? (LumaSettings.GamePaperWhiteNits / LumaSettings.UIPaperWhiteNits) : 1.f;
   color *= scale;
   return linear_to_sRGB_gamma(color, GCT_MIRROR);
}

float3 FinalizeOutput(float3 color)
{
   return color;
}

float3 InverseToneMap(float3 color)
{
   float3 lin = gamma_sRGB_to_linear(color, GCT_MIRROR);
   if (LumaSettings.DisplayMode == 1)
   {
      float peakRatio = max(1.f, LumaSettings.PeakWhiteNits / max(1.f, LumaSettings.GamePaperWhiteNits));
      float luma = max(1e-5f, GetLuminance(lin));
      float boost = lerp(1.f, min(peakRatio, 3.f), saturate((luma - 0.5f) * 2.f));
      lin *= boost;
   }
   return lin;
}

float3 SampleFrostbiteLUT(float3 color, Texture3D<float4> lut, SamplerState lutSampler)
{
   float3 lutIn = linear_to_sRGB_gamma(saturate(color), GCT_NONE);
   lutIn = lutIn * 0.96875f + 0.015625f;
   float3 lutOut = lut.Sample(lutSampler, lutIn).rgb;
   return gamma_sRGB_to_linear(lutOut, GCT_NONE);
}

float3 applyUserTonemap(
   float3 untonemapped,
   Texture3D<float4> colorGradingTexture,
   SamplerState colorGradingTextureSampler_s,
   float3 LUTless)
{
   untonemapped = (isnan(untonemapped) || isinf(untonemapped)) ? 0.f : max(0.f, untonemapped);
   LUTless = (isnan(LUTless) || isinf(LUTless)) ? 0.f : max(0.f, LUTless);

   if (LumaSettings.DisplayMode != 1)
   {
      return SampleFrostbiteLUT(LUTless, colorGradingTexture, colorGradingTextureSampler_s);
   }

   float peakRatio = max(1.f, LumaSettings.PeakWhiteNits / max(1.f, LumaSettings.GamePaperWhiteNits));
   DICESettings settings = DefaultDICESettings(DICE_TYPE_BY_LUMINANCE_PQ_CORRECT_CHANNELS_BEYOND_PEAK_WHITE);
   settings.ShoulderStart = clamp(LumaSettings.GameSettings.ShoulderStart, 0.05f, 0.9f);

   // Clamp input to avoid NaN/Inf in PQ DICE when bright lights hit Bloom
   float3 safeInput = min(untonemapped, 100.f);
   float3 tmHDR = max(0.f, DICETonemap(safeInput + 1e-5f, peakRatio, settings));

   // Apply 3D LUT in SDR range and extrapolate highlights safely
   float3 sdrBase = SampleFrostbiteLUT(LUTless, colorGradingTexture, colorGradingTextureSampler_s);
   float lumaTM = max(0.f, GetLuminance(tmHDR));
   float lumaSDR = max(1e-3f, GetLuminance(sdrBase));
   float highlightRatio = clamp(lumaTM / lumaSDR, 0.f, peakRatio * 2.f);
   float3 graded = sdrBase * highlightRatio;
   return lerp(tmHDR, graded, 0.85f);
}
