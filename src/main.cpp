#include "common.h"
#include "config.h"
#include "device_gate.h"
#include "upscaler_engine.h"
#include "ui_overlay.h"

#ifdef MAJESTIC_DEV_CAPTURE
extern "C" __declspec(dllexport) const char* NAME        = "Majestic Upscaler";
extern "C" __declspec(dllexport) const char* DESCRIPTION = "Majestic Upscaler v2.0.5-dev by D666 — NVIDIA DLSS / AMD FSR 3.1 / Built-in TAA (Dev Capture)";
#else
extern "C" __declspec(dllexport) const char* NAME        = "Majestic Upscaler";
extern "C" __declspec(dllexport) const char* DESCRIPTION = "Majestic Upscaler v2.0.5 by D666 — NVIDIA DLSS / AMD FSR 3.1 / Built-in TAA for GTA V Legacy";
#endif

using namespace gtav_up;

static void on_init_device(reshade::api::device* dev) {
    UpscalerEngine::instance().on_init_device(dev);
}
static void on_destroy_device(reshade::api::device* dev) {
    UpscalerEngine::instance().on_destroy_device(dev);
}
static void on_init_swapchain(reshade::api::swapchain* sc, bool resize) {
    UpscalerEngine::instance().on_init_swapchain(sc, resize);
}
static void on_destroy_swapchain(reshade::api::swapchain* sc, bool resize) {
    UpscalerEngine::instance().on_destroy_swapchain(sc, resize);
}
static void on_destroy_resource(reshade::api::device* dev, reshade::api::resource res) {
    UpscalerEngine::instance().on_destroy_resource(dev, res);
}
static void on_destroy_resource_view(reshade::api::device* dev, reshade::api::resource_view view) {
    UpscalerEngine::instance().on_destroy_resource_view(dev, view);
}
static bool on_create_sampler(reshade::api::device* dev, reshade::api::sampler_desc& desc) {
    return UpscalerEngine::instance().on_create_sampler(dev, desc);
}
static void on_init_sampler(reshade::api::device* dev, const reshade::api::sampler_desc& desc, reshade::api::sampler sampler) {
    UpscalerEngine::instance().on_init_sampler(dev, desc, sampler);
}
static void on_destroy_sampler(reshade::api::device* dev, reshade::api::sampler sampler) {
    UpscalerEngine::instance().on_destroy_sampler(dev, sampler);
}
static void on_init_pipeline(reshade::api::device* dev, reshade::api::pipeline_layout layout,
                             uint32_t count, const reshade::api::pipeline_subobject* subobjects,
                             reshade::api::pipeline pipeline) {
    UpscalerEngine::instance().on_init_pipeline(dev, layout, count, subobjects, pipeline);
}
static void on_destroy_pipeline(reshade::api::device* dev, reshade::api::pipeline pipeline) {
    UpscalerEngine::instance().on_destroy_pipeline(dev, pipeline);
}
static void on_bind_pipeline(reshade::api::command_list* cmd, reshade::api::pipeline_stage stages,
                             reshade::api::pipeline pipeline) {
    UpscalerEngine::instance().on_bind_pipeline(cmd, stages, pipeline);
}
static void on_bind_rt_ds(reshade::api::command_list* cmd, uint32_t count,
                          const reshade::api::resource_view* rtvs, reshade::api::resource_view dsv) {
    UpscalerEngine::instance().on_bind_render_targets_and_depth_stencil(cmd, count, rtvs, dsv);
}
static void on_push_descriptors(reshade::api::command_list* cmd, reshade::api::shader_stage stages,
                                reshade::api::pipeline_layout layout, uint32_t layout_param,
                                const reshade::api::descriptor_table_update& update) {
    UpscalerEngine::instance().on_push_descriptors(cmd, stages, layout, layout_param, update);
}
static void on_map_buffer_region(reshade::api::device* dev, reshade::api::resource res,
                                 uint64_t offset, uint64_t size, reshade::api::map_access access,
                                 void** data) {
    UpscalerEngine::instance().on_map_buffer_region(dev, res, offset, size, access, data);
}
static void on_unmap_buffer_region(reshade::api::device* dev, reshade::api::resource res) {
    UpscalerEngine::instance().on_unmap_buffer_region(dev, res);
}
static bool on_copy_resource(reshade::api::command_list* cmd, reshade::api::resource src,
                             reshade::api::resource dst) {
    return UpscalerEngine::instance().on_copy_resource(cmd, src, dst);
}
static bool on_draw(reshade::api::command_list* cmd, uint32_t vertex_count, uint32_t instance_count,
                    uint32_t first_vertex, uint32_t first_instance) {
    return UpscalerEngine::instance().on_draw(cmd, vertex_count, instance_count, first_vertex, 0, first_instance, false);
}
static bool on_draw_indexed(reshade::api::command_list* cmd, uint32_t index_count, uint32_t instance_count,
                            uint32_t first_index, int32_t vertex_offset, uint32_t first_instance) {
    return UpscalerEngine::instance().on_draw(cmd, index_count, instance_count, first_index, vertex_offset, first_instance, true);
}
static void on_present(reshade::api::command_queue* queue, reshade::api::swapchain* sc,
                       const reshade::api::rect*, const reshade::api::rect*, uint32_t, const reshade::api::rect*) {
    UpscalerEngine::instance().on_present(queue, sc);
}
static void on_reshade_overlay(reshade::api::effect_runtime* runtime) {
    draw_hud_overlay(runtime);
}
static void draw_ui_overlay_addons(reshade::api::effect_runtime* runtime) {
    ImGui::PushID("mj_addons_panel");
    draw_ui_overlay(runtime);
    ImGui::PopID();
}
static void draw_ui_overlay_tab(reshade::api::effect_runtime* runtime) {
    ImGui::PushID("mj_main_tab");
    draw_ui_overlay(runtime);
    ImGui::PopID();
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD fdwReason, LPVOID lpReserved) {
    switch (fdwReason) {
        case DLL_PROCESS_ATTACH: {
            if (!reshade::register_addon(hModule))
                return FALSE;

            auto dir = get_addon_directory(hModule);
            config_set_addon_dir(dir);
            UpscalerEngine::instance().set_addon_dir(dir);

            reshade::register_event<reshade::addon_event::init_device>(on_init_device);
            reshade::register_event<reshade::addon_event::destroy_device>(on_destroy_device);
            reshade::register_event<reshade::addon_event::init_swapchain>(on_init_swapchain);
            reshade::register_event<reshade::addon_event::destroy_swapchain>(on_destroy_swapchain);
            reshade::register_event<reshade::addon_event::destroy_resource>(on_destroy_resource);
            reshade::register_event<reshade::addon_event::destroy_resource_view>(on_destroy_resource_view);
            reshade::register_event<reshade::addon_event::create_sampler>(on_create_sampler);
            reshade::register_event<reshade::addon_event::init_sampler>(on_init_sampler);
            reshade::register_event<reshade::addon_event::destroy_sampler>(on_destroy_sampler);
            reshade::register_event<reshade::addon_event::init_pipeline>(on_init_pipeline);
            reshade::register_event<reshade::addon_event::destroy_pipeline>(on_destroy_pipeline);
            reshade::register_event<reshade::addon_event::bind_pipeline>(on_bind_pipeline);
            reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(on_bind_rt_ds);
            reshade::register_event<reshade::addon_event::push_descriptors>(on_push_descriptors);
            reshade::register_event<reshade::addon_event::map_buffer_region>(on_map_buffer_region);
            reshade::register_event<reshade::addon_event::unmap_buffer_region>(on_unmap_buffer_region);
            reshade::register_event<reshade::addon_event::copy_resource>(on_copy_resource);
            reshade::register_event<reshade::addon_event::draw>(on_draw);
            reshade::register_event<reshade::addon_event::draw_indexed>(on_draw_indexed);
            reshade::register_event<reshade::addon_event::present>(on_present);
            reshade::register_event<reshade::addon_event::reshade_overlay>(on_reshade_overlay);

            reshade::register_overlay(nullptr, draw_ui_overlay_addons);
            reshade::register_overlay("Majestic Upscaler", draw_ui_overlay_tab);
#ifdef MAJESTIC_DEV_CAPTURE
            log_info("Loaded Majestic Upscaler v2.0.5-dev by D666 (DLSS / FSR 3.1 / Built-in TAA, F11 raw capture enabled).");
#else
            log_info("Loaded Majestic Upscaler v2.0.5 by D666 (DLSS / FSR 3.1 / Built-in TAA, Web UI gate active).");
#endif
            break;
        }
        case DLL_PROCESS_DETACH: {
            if (lpReserved == nullptr) {
                reshade::unregister_overlay("Majestic Upscaler", draw_ui_overlay_tab);
                reshade::unregister_overlay(nullptr, draw_ui_overlay_addons);
                reshade::unregister_event<reshade::addon_event::reshade_overlay>(on_reshade_overlay);
                reshade::unregister_event<reshade::addon_event::init_device>(on_init_device);
                reshade::unregister_event<reshade::addon_event::destroy_device>(on_destroy_device);
                reshade::unregister_event<reshade::addon_event::init_swapchain>(on_init_swapchain);
                reshade::unregister_event<reshade::addon_event::destroy_swapchain>(on_destroy_swapchain);
                reshade::unregister_event<reshade::addon_event::destroy_resource>(on_destroy_resource);
                reshade::unregister_event<reshade::addon_event::destroy_resource_view>(on_destroy_resource_view);
                reshade::unregister_event<reshade::addon_event::create_sampler>(on_create_sampler);
                reshade::unregister_event<reshade::addon_event::init_sampler>(on_init_sampler);
                reshade::unregister_event<reshade::addon_event::destroy_sampler>(on_destroy_sampler);
                reshade::unregister_event<reshade::addon_event::init_pipeline>(on_init_pipeline);
                reshade::unregister_event<reshade::addon_event::destroy_pipeline>(on_destroy_pipeline);
                reshade::unregister_event<reshade::addon_event::bind_pipeline>(on_bind_pipeline);
                reshade::unregister_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(on_bind_rt_ds);
                reshade::unregister_event<reshade::addon_event::push_descriptors>(on_push_descriptors);
                reshade::unregister_event<reshade::addon_event::map_buffer_region>(on_map_buffer_region);
                reshade::unregister_event<reshade::addon_event::unmap_buffer_region>(on_unmap_buffer_region);
                reshade::unregister_event<reshade::addon_event::copy_resource>(on_copy_resource);
                reshade::unregister_event<reshade::addon_event::draw>(on_draw);
                reshade::unregister_event<reshade::addon_event::draw_indexed>(on_draw_indexed);
                reshade::unregister_event<reshade::addon_event::present>(on_present);
                reshade::unregister_addon(hModule);
            }
            break;
        }
    }
    return TRUE;
}
