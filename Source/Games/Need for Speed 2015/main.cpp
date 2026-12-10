#define GAME_NFS2015 1

#define ENABLE_NGX 1
#define ENABLE_POST_DRAW_DISPATCH_CALLBACK 1

#include "..\..\Core\core.hpp"

namespace
{
   const uint32_t kTaaResolveCsHash = 0x060ACA92;
   const uint32_t kVelocityVsHash = 0x92B7F492;

   struct GameDeviceDataNFS2015 final : public GameDeviceData
   {
      bool dlaa_drew_this_frame = false;
      bool enable_dlaa = true;
      bool cam_valid_this_frame = false;
      float cam_jitter_clip_x = 0.f;
      float cam_jitter_clip_y = 0.f;
      float cam_proj_m11 = 1.732f;
      float cam_near = 0.1f;
      uint32_t taa_hits = 0;
      const char* status = "Waiting for 0x060ACA92";
      com_ptr<ID3D11Texture2D> typed_depth;
      uint32_t typed_depth_w = 0;
      uint32_t typed_depth_h = 0;
      com_ptr<ID3D11Texture2D> sr_output_color;
      com_ptr<ID3D11ShaderResourceView> sr_output_srv;
      com_ptr<ID3D11ComputeShader> copy_cs;
      com_ptr<ID3D11Buffer> cam_cb_staging;
      uint32_t sr_out_w = 0;
      uint32_t sr_out_h = 0;
      bool sr_output_recreated = false;
   };

   GameDeviceDataNFS2015& GetGameDeviceData(DeviceData& device_data)
   {
      return *static_cast<GameDeviceDataNFS2015*>(device_data.game);
   }
} // namespace

class NeedForSpeed2015 final : public Game
{
public:
   void OnInit(bool async) override
   {
      std::vector<ShaderDefineData> game_shader_defines_data = {
         {"ENABLE_DLAA", '1', true, false, "Enable Luma DLAA / TAA replacement", 1},
      };
      shader_defines_data.append_range(game_shader_defines_data);

      GetShaderDefineData(POST_PROCESS_SPACE_TYPE_HASH).SetDefaultValue('0');
      GetShaderDefineData(EARLY_DISPLAY_ENCODING_HASH).SetDefaultValue('0');
      GetShaderDefineData(VANILLA_ENCODING_TYPE_HASH).SetDefaultValue('0');
      GetShaderDefineData(GAMMA_CORRECTION_TYPE_HASH).SetDefaultValue('1');
      GetShaderDefineData(UI_DRAW_TYPE_HASH).SetDefaultValue('2');

      redirected_shader_hashes["Tonemap"] = {
         "D11C7B85",
         "54D9B89F",
         "9FEAFC96",
         "31A59248",
         "54B0FAE2",
      };
   }

   void LoadConfigs() override
   {
      reshade::get_config_value(nullptr, NAME, "BloomStrength", cb_luma_global_settings.GameSettings.BloomStrength);
      reshade::get_config_value(nullptr, NAME, "VignetteStrength", cb_luma_global_settings.GameSettings.VignetteStrength);
      reshade::get_config_value(nullptr, NAME, "FilmGrainStrength", cb_luma_global_settings.GameSettings.FilmGrainStrength);
      reshade::get_config_value(nullptr, NAME, "ShoulderStart", cb_luma_global_settings.GameSettings.ShoulderStart);
      reshade::get_config_value(nullptr, NAME, "ChromaticAberrationStrength", cb_luma_global_settings.GameSettings.ChromaticAberrationStrength);
      reshade::get_config_value(nullptr, NAME, "LensDistortionStrength", cb_luma_global_settings.GameSettings.LensDistortionStrength);
      reshade::get_config_value(nullptr, NAME, "ScreenDistortionStrength", cb_luma_global_settings.GameSettings.ScreenDistortionStrength);
   }

   void OnCreateDevice(ID3D11Device* native_device, DeviceData& device_data) override
   {
      device_data.game = new GameDeviceDataNFS2015();
   }

   void OnPresent(ID3D11Device* native_device, DeviceData& device_data) override
   {
      auto& gd = GetGameDeviceData(device_data);
      gd.dlaa_drew_this_frame = false;
      gd.cam_valid_this_frame = false;
      device_data.force_reset_sr = !device_data.has_drawn_sr;
      device_data.has_drawn_sr = false;
   }

   DrawOrDispatchOverrideType OnDrawOrDispatch(
      ID3D11Device* native_device,
      ID3D11DeviceContext* native_device_context,
      CommandListData& cmd_list_data,
      DeviceData& device_data,
      reshade::api::shader_stage stages,
      const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes,
      bool is_custom_pass,
      bool& updated_cbuffers,
      std::function<void()>* original_draw_dispatch_func) override
   {
      auto& gd = GetGameDeviceData(device_data);

      // Capture Frostbite viewConstants (cb2) from velocity pass 0x92B7F492 once per frame for subpixel jitter
      if (!gd.cam_valid_this_frame && original_shader_hashes.Contains(kVelocityVsHash, reshade::api::shader_stage::vertex))
      {
         com_ptr<ID3D11DeviceContext1> ctx1;
         if (SUCCEEDED(native_device_context->QueryInterface(IID_PPV_ARGS(&ctx1))) && ctx1)
         {
            com_ptr<ID3D11Buffer> cb2;
            UINT first_const = 0, num_consts = 0;
            ctx1->VSGetConstantBuffers1(2, 1, &cb2, &first_const, &num_consts);
            if (cb2)
            {
               D3D11_BUFFER_DESC bd = {};
               cb2->GetDesc(&bd);
               const UINT byte_off = first_const * 16u;
               if (byte_off + 160u <= bd.ByteWidth)
               {
                  if (!gd.cam_cb_staging)
                  {
                     D3D11_BUFFER_DESC sd = {};
                     sd.ByteWidth = 160u;
                     sd.Usage = D3D11_USAGE_STAGING;
                     sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                     native_device->CreateBuffer(&sd, nullptr, &gd.cam_cb_staging);
                  }
                  if (gd.cam_cb_staging)
                  {
                     D3D11_BOX box = { byte_off, 0, 0, byte_off + 160u, 1, 1 };
                     native_device_context->CopySubresourceRegion(gd.cam_cb_staging.get(), 0, 0, 0, 0, cb2.get(), 0, &box);
                     D3D11_MAPPED_SUBRESOURCE mapped = {};
                     if (SUCCEEDED(native_device_context->Map(gd.cam_cb_staging.get(), 0, D3D11_MAP_READ, 0, &mapped)))
                     {
                        const float* r = static_cast<const float*>(mapped.pData);
                        if (fabsf(r[5 * 4 + 0]) < 1e-3f && fabsf(r[5 * 4 + 1]) < 1e-3f && fabsf(r[5 * 4 + 2]) < 1e-3f && fabsf(r[5 * 4 + 3] - 1.f) < 1e-3f && fabsf(r[9 * 4 + 2] + 1.f) < 1e-2f)
                        {
                           gd.cam_proj_m11 = r[7 * 4 + 1];
                           gd.cam_jitter_clip_x = r[6 * 4 + 2];
                           gd.cam_jitter_clip_y = r[7 * 4 + 2];
                           gd.cam_near = r[8 * 4 + 3];
                           gd.cam_valid_this_frame = true;
                        }
                        native_device_context->Unmap(gd.cam_cb_staging.get(), 0);
                     }
                  }
               }
            }
         }
         return DrawOrDispatchOverrideType::None;
      }

      if (!original_shader_hashes.Contains(kTaaResolveCsHash, reshade::api::shader_stage::compute))
      {
         return DrawOrDispatchOverrideType::None;
      }

      gd.taa_hits++;
      if (!gd.enable_dlaa)
      {
         gd.status = "DLAA disabled (vanilla TAA)";
         return DrawOrDispatchOverrideType::None;
      }
      if (gd.dlaa_drew_this_frame)
      {
         return DrawOrDispatchOverrideType::None;
      }
      if (device_data.sr_type == SR::Type::None)
      {
         gd.status = "sr_type=None (select DLSS in Luma > Super Resolution)";
         return DrawOrDispatchOverrideType::None;
      }
      if (device_data.sr_suppressed)
      {
         gd.status = "SR suppressed by core";
         return DrawOrDispatchOverrideType::None;
      }

      auto* instance = device_data.GetSRInstanceData();
      auto* impl = sr_implementations.count(device_data.sr_type) ? sr_implementations[device_data.sr_type].get() : nullptr;
      if (!instance || !impl)
      {
         gd.status = "no SR instance/impl";
         return DrawOrDispatchOverrideType::None;
      }

      com_ptr<ID3D11ShaderResourceView> srvs[5] = {};
      com_ptr<ID3D11UnorderedAccessView> uavs[4] = {};
      native_device_context->CSGetShaderResources(0, 5, &srvs[0]);
      native_device_context->CSGetUnorderedAccessViews(0, 4, &uavs[0]);

      com_ptr<ID3D11Resource> depth_res;
      com_ptr<ID3D11Resource> mv_res;
      com_ptr<ID3D11Resource> color_res;
      com_ptr<ID3D11Resource> out_res;

      if (srvs[0]) srvs[0]->GetResource(&depth_res);
      if (srvs[1]) srvs[1]->GetResource(&mv_res);
      if (srvs[3]) srvs[3]->GetResource(&color_res);
      if (uavs[2]) uavs[2]->GetResource(&out_res);

      if (!depth_res || !mv_res || !color_res || !out_res)
      {
         return DrawOrDispatchOverrideType::None;
      }

      // Convert R32_TYPELESS depth to R32_FLOAT for DLSS
      ID3D11Resource* dlss_depth = depth_res.get();
      com_ptr<ID3D11Texture2D> depth_tex;
      if (SUCCEEDED(depth_res->QueryInterface(IID_PPV_ARGS(&depth_tex))) && depth_tex)
      {
         D3D11_TEXTURE2D_DESC dd = {};
         depth_tex->GetDesc(&dd);
         if (dd.Format == DXGI_FORMAT_R32_TYPELESS)
         {
            if (!gd.typed_depth || gd.typed_depth_w != dd.Width || gd.typed_depth_h != dd.Height)
            {
               D3D11_TEXTURE2D_DESC td = {};
               td.Width = dd.Width;
               td.Height = dd.Height;
               td.MipLevels = 1;
               td.ArraySize = 1;
               td.Format = DXGI_FORMAT_R32_FLOAT;
               td.SampleDesc.Count = 1;
               td.Usage = D3D11_USAGE_DEFAULT;
               td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
               gd.typed_depth.reset();
               if (SUCCEEDED(native_device->CreateTexture2D(&td, nullptr, &gd.typed_depth)))
               {
                  gd.typed_depth_w = dd.Width;
                  gd.typed_depth_h = dd.Height;
               }
            }
            if (gd.typed_depth)
            {
               native_device_context->CopyResource(gd.typed_depth.get(), depth_res.get());
               dlss_depth = gd.typed_depth.get();
            }
         }
      }

      SR::SuperResolutionImpl::DrawData draw_data = {};
      draw_data.source_color = color_res.get();
      draw_data.output_color = out_res.get();
      draw_data.depth_buffer = dlss_depth;
      draw_data.motion_vectors = mv_res.get();
      draw_data.jitter_x = gd.cam_valid_this_frame ? (-gd.cam_jitter_clip_x * 0.5f * static_cast<float>(draw_data.render_width)) : 0.0f;
      draw_data.jitter_y = gd.cam_valid_this_frame ? (gd.cam_jitter_clip_y * 0.5f * static_cast<float>(draw_data.render_height)) : 0.0f;
      draw_data.render_width = static_cast<uint32_t>(device_data.render_resolution.x);
      draw_data.render_height = static_cast<uint32_t>(device_data.render_resolution.y);
      if (draw_data.render_width == 0 || draw_data.render_height == 0)
      {
         com_ptr<ID3D11Texture2D> color_tex;
         if (SUCCEEDED(color_res->QueryInterface(IID_PPV_ARGS(&color_tex))) && color_tex)
         {
            D3D11_TEXTURE2D_DESC desc = {};
            color_tex->GetDesc(&desc);
            draw_data.render_width = desc.Width;
            draw_data.render_height = desc.Height;
         }
      }

      static bool logged_once = false;
      if (!logged_once)
      {
         logged_once = true;
         auto log_tex = [](const char* name, ID3D11Resource* res) {
            com_ptr<ID3D11Texture2D> tex;
            if (res && SUCCEEDED(res->QueryInterface(IID_PPV_ARGS(&tex))) && tex)
            {
               D3D11_TEXTURE2D_DESC d = {};
               tex->GetDesc(&d);
               char buf[160];
               sprintf_s(buf, "[NFS2015] %s: %ux%u fmt=%u bind=0x%x", name, d.Width, d.Height, static_cast<unsigned>(d.Format), d.BindFlags);
               reshade::log::message(reshade::log::level::info, buf);
            }
         };
         log_tex("depth(t0)", depth_res.get());
         log_tex("mv(t1)", mv_res.get());
         log_tex("color(t3)", color_res.get());
         log_tex("out(u2)", out_res.get());
      }

      // Create dedicated SR output texture + SRV + Copy CS (like Mass Effect Andromeda)
      if (!gd.sr_output_color || gd.sr_out_w != draw_data.render_width || gd.sr_out_h != draw_data.render_height)
      {
         D3D11_TEXTURE2D_DESC od = {};
         od.Width = draw_data.render_width;
         od.Height = draw_data.render_height;
         od.MipLevels = 1;
         od.ArraySize = 1;
         od.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
         od.SampleDesc.Count = 1;
         od.Usage = D3D11_USAGE_DEFAULT;
         od.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
         gd.sr_output_color.reset();
         gd.sr_output_srv.reset();
         if (SUCCEEDED(native_device->CreateTexture2D(&od, nullptr, &gd.sr_output_color)) && gd.sr_output_color)
         {
            D3D11_SHADER_RESOURCE_VIEW_DESC srv_d = {};
            srv_d.Format = od.Format;
            srv_d.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            srv_d.Texture2D.MipLevels = 1;
            native_device->CreateShaderResourceView(gd.sr_output_color.get(), &srv_d, &gd.sr_output_srv);
            gd.sr_out_w = draw_data.render_width;
            gd.sr_out_h = draw_data.render_height;
            gd.sr_output_recreated = true;
         }
      }
      if (!gd.copy_cs)
      {
         static const char* kCopyCsSrc =
            "Texture2D<float4> src : register(t0);\n"
            "RWTexture2D<float4> dst : register(u0);\n"
            "[numthreads(8, 8, 1)]\n"
            "void main(uint3 id : SV_DispatchThreadID)\n"
            "{\n"
            "   uint w, h;\n"
            "   dst.GetDimensions(w, h);\n"
            "   if (id.x < w && id.y < h)\n"
            "      dst[id.xy] = float4(max(0.0, src.Load(int3(id.xy, 0)).rgb), 1.0);\n"
            "}\n";
         if (HMODULE d3dcomp = LoadLibraryA("d3dcompiler_47.dll"))
         {
            using PFN_D3DCompile = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
            if (auto fn = reinterpret_cast<PFN_D3DCompile>(GetProcAddress(d3dcomp, "D3DCompile")))
            {
               com_ptr<ID3DBlob> blob;
               if (SUCCEEDED(fn(kCopyCsSrc, strlen(kCopyCsSrc), "CopyCS", nullptr, nullptr, "main", "cs_5_0", 0, 0, &blob, nullptr)) && blob)
               {
                  native_device->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &gd.copy_cs);
               }
            }
         }
      }
      if (!gd.sr_output_color || !gd.sr_output_srv || !gd.copy_cs)
      {
         gd.status = "failed to create sr_output_color / copy_cs";
         return DrawOrDispatchOverrideType::None;
      }

      if (native_device_context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
      {
         gd.status = "Deferred context (cannot run DLSS directly)";
         return DrawOrDispatchOverrideType::None;
      }

      // Cache full state BEFORE unbinding CS UAVs/SRVs
      DrawStateStack<DrawStateStackType::FullGraphics> graphics_state;
      DrawStateStack<DrawStateStackType::Compute> compute_state;
      graphics_state.Cache(native_device_context, device_data.uav_max_count);
      compute_state.Cache(native_device_context, device_data.uav_max_count);

      // Unbind CS UAVs/SRVs before DLSS evaluates on the same resources
      ID3D11UnorderedAccessView* null_uavs[4] = {};
      ID3D11ShaderResourceView* null_srvs[5] = {};
      native_device_context->CSSetUnorderedAccessViews(0, 4, null_uavs, nullptr);
      native_device_context->CSSetShaderResources(0, 5, null_srvs);

      SR::SettingsData settings_data = {};
      settings_data.output_width = draw_data.render_width;
      settings_data.output_height = draw_data.render_height;
      settings_data.render_width = draw_data.render_width;
      settings_data.render_height = draw_data.render_height;
      settings_data.hdr = true;
      settings_data.inverted_depth = true;
      settings_data.mvs_jittered = false;
      settings_data.mvs_x_scale = -0.5f * static_cast<float>(draw_data.render_width);
      settings_data.mvs_y_scale = 0.5f * static_cast<float>(draw_data.render_height);
      settings_data.auto_exposure = true;
      settings_data.render_preset = dlss_render_preset;
      impl->UpdateSettings(instance, native_device_context, settings_data);

      draw_data.reset = device_data.force_reset_sr;
      draw_data.output_color = gd.sr_output_color.get();
      draw_data.vert_fov = (gd.cam_proj_m11 > 0.f) ? (2.f * atanf(1.f / gd.cam_proj_m11)) : 1.047f;
      draw_data.near_plane = gd.cam_near;
      draw_data.far_plane = 1000.0f;
      draw_data.frame_index = cb_luma_global_settings.FrameIndex;

      const bool drawn = impl->Draw(instance, native_device_context, draw_data);

      if (drawn)
      {
         if (std::exchange(gd.sr_output_recreated, false) && device_data.sr_type == SR::Type::DLSS)
         {
            SR::SettingsData recreate_settings = settings_data;
            recreate_settings.mvs_jittered = !recreate_settings.mvs_jittered;
            impl->UpdateSettings(instance, native_device_context, recreate_settings);
         }
         native_device_context->CSSetShader(gd.copy_cs.get(), nullptr, 0);
         ID3D11UnorderedAccessView* copy_uavs[D3D11_1_UAV_SLOT_COUNT] = {uavs[2].get()};
         native_device_context->CSSetUnorderedAccessViews(0, (std::max)(device_data.uav_max_count, 4u), copy_uavs, nullptr);
         ID3D11ShaderResourceView* copy_srv = gd.sr_output_srv.get();
         native_device_context->CSSetShaderResources(0, 1, &copy_srv);
         native_device_context->Dispatch((draw_data.render_width + 7) / 8, (draw_data.render_height + 7) / 8, 1);

         ID3D11ShaderResourceView* clr_srv = nullptr;
         native_device_context->CSSetShaderResources(0, 1, &clr_srv);
         ID3D11UnorderedAccessView* clr_uav = nullptr;
         native_device_context->CSSetUnorderedAccessViews(0, 1, &clr_uav, nullptr);

         graphics_state.Restore(native_device_context);
         compute_state.Restore(native_device_context);

         gd.dlaa_drew_this_frame = true;
         device_data.has_drawn_sr = true;
         gd.status = "DLAA Active";
         return DrawOrDispatchOverrideType::Replaced;
      }

      graphics_state.Restore(native_device_context);
      compute_state.Restore(native_device_context);

      gd.status = "impl->Draw returned false";
      return DrawOrDispatchOverrideType::None;
   }

   void DrawImGuiSettings(DeviceData& device_data) override
   {
      auto& gd = GetGameDeviceData(device_data);
      ImGui::Checkbox("Enable DLAA (replace 0x060ACA92)", &gd.enable_dlaa);
      ImGui::Text("NFS2015 TAA (0x060ACA92) hits: %u", gd.taa_hits);
      ImGui::Text("SR type: %d (DLSS = %d)", static_cast<int>(device_data.sr_type), static_cast<int>(SR::Type::DLSS));
      ImGui::Text("Status: %s", gd.status);

      ImGui::SeparatorText("HDR & Post-Processing");
      bool settings_changed = false;
      if (ImGui::SliderFloat("Bloom", &cb_luma_global_settings.GameSettings.BloomStrength, 0.f, 2.f))
      {
         reshade::set_config_value(nullptr, NAME, "BloomStrength", cb_luma_global_settings.GameSettings.BloomStrength);
         settings_changed = true;
      }
      if (ImGui::SliderFloat("Vignette", &cb_luma_global_settings.GameSettings.VignetteStrength, 0.f, 2.f))
      {
         reshade::set_config_value(nullptr, NAME, "VignetteStrength", cb_luma_global_settings.GameSettings.VignetteStrength);
         settings_changed = true;
      }
      if (ImGui::SliderFloat("Film Grain", &cb_luma_global_settings.GameSettings.FilmGrainStrength, 0.f, 2.f))
      {
         reshade::set_config_value(nullptr, NAME, "FilmGrainStrength", cb_luma_global_settings.GameSettings.FilmGrainStrength);
         settings_changed = true;
      }
      if (ImGui::SliderFloat("HDR Shoulder Start", &cb_luma_global_settings.GameSettings.ShoulderStart, 0.05f, 0.75f))
      {
         reshade::set_config_value(nullptr, NAME, "ShoulderStart", cb_luma_global_settings.GameSettings.ShoulderStart);
         settings_changed = true;
      }
      if (ImGui::SliderFloat("Chromatic Aberration", &cb_luma_global_settings.GameSettings.ChromaticAberrationStrength, 0.f, 1.f))
      {
         reshade::set_config_value(nullptr, NAME, "ChromaticAberrationStrength", cb_luma_global_settings.GameSettings.ChromaticAberrationStrength);
         settings_changed = true;
      }
      if (ImGui::SliderFloat("Lens Distortion", &cb_luma_global_settings.GameSettings.LensDistortionStrength, 0.f, 1.f))
      {
         reshade::set_config_value(nullptr, NAME, "LensDistortionStrength", cb_luma_global_settings.GameSettings.LensDistortionStrength);
         settings_changed = true;
      }
      if (ImGui::SliderFloat("Screen Distortion / Raindrops", &cb_luma_global_settings.GameSettings.ScreenDistortionStrength, 0.f, 1.f))
      {
         reshade::set_config_value(nullptr, NAME, "ScreenDistortionStrength", cb_luma_global_settings.GameSettings.ScreenDistortionStrength);
         settings_changed = true;
      }
      if (settings_changed)
      {
         device_data.cb_luma_global_settings_dirty = true;
      }
   }
};

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved)
{
   if (ul_reason_for_call == DLL_PROCESS_ATTACH)
   {
      Globals::SetGlobals(PROJECT_NAME, "Need for Speed (2015)", "", 1);

      cb_luma_global_settings.GameSettings.BloomStrength = 1.0f;
      cb_luma_global_settings.GameSettings.VignetteStrength = 1.0f;
      cb_luma_global_settings.GameSettings.FilmGrainStrength = 1.0f;
      cb_luma_global_settings.GameSettings.ShoulderStart = 0.11f;
      cb_luma_global_settings.GameSettings.ChromaticAberrationStrength = 1.0f;
      cb_luma_global_settings.GameSettings.LensDistortionStrength = 1.0f;
      cb_luma_global_settings.GameSettings.ScreenDistortionStrength = 1.0f;

      swapchain_format_upgrade_type = TextureFormatUpgradesType::AllowedEnabled;
      swapchain_upgrade_type = SwapchainUpgradeType::scRGB;
      texture_format_upgrades_type = TextureFormatUpgradesType::AllowedEnabled;
      texture_format_upgrades_2d_size_filters = static_cast<uint32_t>(TextureFormatUpgrades2DSizeFilters::SwapchainResolution);
      force_disable_display_composition = false;
      texture_upgrade_formats = {
         reshade::api::format::r8g8b8a8_unorm,
         reshade::api::format::r8g8b8a8_unorm_srgb,
         reshade::api::format::r8g8b8a8_typeless,
         reshade::api::format::r8g8b8x8_unorm,
         reshade::api::format::r8g8b8x8_unorm_srgb,
      };

      game = new NeedForSpeed2015();
   }

   CoreMain(hModule, ul_reason_for_call, lpReserved);

   return TRUE;
}
