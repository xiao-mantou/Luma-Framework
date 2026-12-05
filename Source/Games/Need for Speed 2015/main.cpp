#define GAME_NFS2015 1

#define ENABLE_NGX 1
#define ENABLE_POST_DRAW_DISPATCH_CALLBACK 1

#include "..\..\Core\core.hpp"

namespace
{
   const uint32_t kTaaResolveCsHash = 0x060ACA92;

   struct GameDeviceDataNFS2015 final : public GameDeviceData
   {
      bool dlaa_drew_this_frame = false;
      bool enable_dlaa = true;
      uint32_t taa_hits = 0;
      const char* status = "Waiting for 0x060ACA92";
      com_ptr<ID3D11Texture2D> typed_depth;
      uint32_t typed_depth_w = 0;
      uint32_t typed_depth_h = 0;
      com_ptr<ID3D11Texture2D> sr_output_color;
      com_ptr<ID3D11ShaderResourceView> sr_output_srv;
      com_ptr<ID3D11ComputeShader> copy_cs;
      com_ptr<ID3D11Buffer> cb0_staging;
      uint32_t cb0_staging_size = 0;
      uint32_t cb0_log_frames = 0;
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
      GetShaderDefineData(GAMMA_CORRECTION_TYPE_HASH).SetDefaultValue('0');
      GetShaderDefineData(UI_DRAW_TYPE_HASH).SetDefaultValue('0');
   }

   void OnCreateDevice(ID3D11Device* native_device, DeviceData& device_data) override
   {
      device_data.game = new GameDeviceDataNFS2015();
   }

   void OnPresent(ID3D11Device* native_device, DeviceData& device_data) override
   {
      GetGameDeviceData(device_data).dlaa_drew_this_frame = false;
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
      if (!original_shader_hashes.Contains(kTaaResolveCsHash, reshade::api::shader_stage::compute))
      {
         return DrawOrDispatchOverrideType::None;
      }

      auto& gd = GetGameDeviceData(device_data);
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
      draw_data.jitter_x = 0.0f;
      draw_data.jitter_y = 0.0f;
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
            "RWTexture2D<float3> dst : register(u0);\n"
            "[numthreads(8, 8, 1)]\n"
            "void main(uint3 id : SV_DispatchThreadID)\n"
            "{\n"
            "   uint w, h;\n"
            "   dst.GetDimensions(w, h);\n"
            "   if (id.x < w && id.y < h)\n"
            "      dst[id.xy] = src.Load(int3(id.xy, 0)).rgb;\n"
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

      // Probe cb0[8..15] (g_invJitteredViewProjection vs g_invUnjitteredViewProjection) for first 4 frames
      if (gd.cb0_log_frames < 4)
      {
         com_ptr<ID3D11Buffer> cb0;
         native_device_context->CSGetConstantBuffers(0, 1, &cb0);
         if (cb0)
         {
            D3D11_BUFFER_DESC bd = {};
            cb0->GetDesc(&bd);
            if (bd.ByteWidth >= 256)
            {
               if (!gd.cb0_staging || gd.cb0_staging_size != bd.ByteWidth)
               {
                  D3D11_BUFFER_DESC sd = {};
                  sd.ByteWidth = bd.ByteWidth;
                  sd.Usage = D3D11_USAGE_STAGING;
                  sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                  gd.cb0_staging.reset();
                  if (SUCCEEDED(native_device->CreateBuffer(&sd, nullptr, &gd.cb0_staging)))
                  {
                     gd.cb0_staging_size = bd.ByteWidth;
                  }
               }
               if (gd.cb0_staging)
               {
                  native_device_context->CopyResource(gd.cb0_staging.get(), cb0.get());
                  D3D11_MAPPED_SUBRESOURCE mapped = {};
                  if (SUCCEEDED(native_device_context->Map(gd.cb0_staging.get(), 0, D3D11_MAP_READ, 0, &mapped)))
                  {
                     const float* f = static_cast<const float*>(mapped.pData);
                     // cb0[8..11] = floats 32..47, cb0[12..15] = floats 48..63
                     char buf[256];
                     sprintf_s(buf, "[NFS2015] cb0 f=%u jit_col0=(%.5f,%.5f,%.5f,%.5f) unjit_col0=(%.5f,%.5f,%.5f,%.5f) diff2=(%.6f,%.6f)",
                        gd.cb0_log_frames,
                        f[32], f[33], f[34], f[35],
                        f[48], f[49], f[50], f[51],
                        f[40] - f[56], f[41] - f[57]);
                     reshade::log::message(reshade::log::level::info, buf);
                     native_device_context->Unmap(gd.cb0_staging.get(), 0);
                     gd.cb0_log_frames++;
                  }
               }
            }
         }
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

      draw_data.output_color = gd.sr_output_color.get();
      draw_data.vert_fov = 1.047f;
      draw_data.near_plane = 0.1f;
      draw_data.far_plane = 1000.0f;
      draw_data.frame_index = cb_luma_global_settings.FrameIndex;

      static bool logged_draw_args = false;
      if (!logged_draw_args)
      {
         logged_draw_args = true;
         char buf[256];
         sprintf_s(buf, "[NFS2015] Pre-Draw: sr_type=%d inst=%p rw=%u rh=%u dev_render=%.0fx%.0f dev_out=%.0fx%.0f",
            static_cast<int>(device_data.sr_type), instance,
            draw_data.render_width, draw_data.render_height,
            device_data.render_resolution.x, device_data.render_resolution.y,
            device_data.output_resolution.x, device_data.output_resolution.y);
         reshade::log::message(reshade::log::level::info, buf);
      }

      const bool drawn = impl->Draw(instance, native_device_context, draw_data);

      static bool logged_drawn = false;
      if (!logged_drawn)
      {
         logged_drawn = true;
         reshade::log::message(reshade::log::level::info, drawn ? "[NFS2015] impl->Draw returned TRUE" : "[NFS2015] impl->Draw returned FALSE");
      }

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
   }
};

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved)
{
   if (ul_reason_for_call == DLL_PROCESS_ATTACH)
   {
      Globals::SetGlobals(PROJECT_NAME, "Need for Speed (2015)", "", 1);

      swapchain_format_upgrade_type = TextureFormatUpgradesType::None;
      swapchain_upgrade_type = SwapchainUpgradeType::None;
      texture_format_upgrades_type = TextureFormatUpgradesType::None;
      force_disable_display_composition = true;

      game = new NeedForSpeed2015();
   }

   CoreMain(hModule, ul_reason_for_call, lpReserved);

   return TRUE;
}
