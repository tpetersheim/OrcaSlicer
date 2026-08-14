#include "PluginHostBindings.hpp"
#include "slic3r/plugin/PluginBindingUtils.hpp"

#include <libslic3r/Config.hpp>
#include <libslic3r/Preset.hpp>
#include <libslic3r/PresetBundle.hpp>
#include <libslic3r/PrintConfig.hpp>
#include <slic3r/GUI/GUI.hpp>
#include <slic3r/GUI/GUI_App.hpp>
#include <slic3r/GUI/Tab.hpp>

#include <pybind11/stl.h>

#include <algorithm>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace py = pybind11;

namespace Slic3r {
namespace {

py::list current_filament_presets(PresetBundle& bundle)
{
    py::list presets;
    for (const std::string& preset_name : bundle.filament_presets) {
        Preset* preset = bundle.filaments.find_preset(preset_name);
        if (preset == nullptr)
            presets.append(py::none());
        else
            presets.append(py::cast(preset, py::return_value_policy::reference));
    }
    return presets;
}

PresetCollection& printer_presets(PresetBundle& bundle)
{
    return static_cast<PresetCollection&>(bundle.printers);
}

bool key_in(const std::vector<std::string>& keys, const std::string& key)
{
    return std::find(keys.begin(), keys.end(), key) != keys.end();
}

Preset::Type type_for_setting(const std::string& key)
{
    if (key_in(Preset::filament_options(), key))
        return Preset::TYPE_FILAMENT;
    if (key_in(Preset::print_options(), key))
        return Preset::TYPE_PRINT;
    if (key_in(Preset::printer_options(), key))
        throw std::runtime_error("refusing to mutate printer/machine key '" + key + "'");
    throw std::runtime_error("unknown setting key '" + key + "'");
}

void broadcast_vector_if_needed(DynamicPrintConfig& patch, const DynamicPrintConfig& current,
                                const std::string& key)
{
    const ConfigOption* incoming = patch.option(key);
    const ConfigOption* existing = current.option(key);
    if (incoming == nullptr || existing == nullptr
        || !incoming->is_vector() || !existing->is_vector())
        return;
    auto* in_vec = static_cast<const ConfigOptionVectorBase*>(incoming);
    auto* ex_vec = static_cast<const ConfigOptionVectorBase*>(existing);
    if (in_vec->size() != 1 || ex_vec->size() <= 1)
        return;
    ConfigOption* filled = existing->clone();
    auto* filled_vec = static_cast<ConfigOptionVectorBase*>(filled);
    for (size_t i = 0; i < filled_vec->size(); ++i)
        filled_vec->set_at(incoming, i, 0);
    patch.set_key_value(key, filled);
}

// Mutate the edited process/filament presets the same way Tab::load_config does
// when a GUI field changes: write the option, mark dirty, reload the tab, and
// let Tab::update() call MainFrame::on_config_changed. Preset edits are NOT on
// the Plater undo stack (changing wall_loops in the Print tab is not Ctrl+Z-
// able either); revert by applying the previous serialized values.
std::vector<std::string> apply_live_settings(PresetBundle& /*bundle*/, const py::dict& settings)
{
    if (wxTheApp == nullptr)
        throw std::runtime_error("OrcaSlicer application is not initialized");
    if (GUI::wxGetApp().plater() == nullptr)
        throw std::runtime_error("Plater is not available");

    std::map<Preset::Type, DynamicPrintConfig> patches;
    std::vector<std::string> applied;
    ConfigSubstitutionContext ctx{ForwardCompatibilitySubstitutionRule::Disable};

    for (auto item : settings) {
        const std::string key = py::cast<std::string>(item.first);
        const std::string value = py::str(item.second);
        const Preset::Type type = type_for_setting(key);
        patches[type].set_deserialize(key, value, ctx);
        applied.push_back(key);
    }
    if (applied.empty())
        return applied;

    for (auto& [type, patch] : patches) {
        GUI::Tab* tab = GUI::wxGetApp().get_tab(type);
        if (tab == nullptr)
            throw std::runtime_error("settings tab is not available yet");
        DynamicPrintConfig* current = tab->get_config();
        if (current == nullptr)
            throw std::runtime_error("edited preset config is not available");
        for (const std::string& key : patch.keys())
            broadcast_vector_if_needed(patch, *current, key);
        tab->load_config(patch);
    }
    return applied;
}

} // namespace

void host_bindings::register_presets(py::module_& host)
{
    py::enum_<Preset::Type>(host, "PresetType")
        .value("Invalid", Preset::TYPE_INVALID)
        .value("Print", Preset::TYPE_PRINT)
        .value("SlaPrint", Preset::TYPE_SLA_PRINT)
        .value("Filament", Preset::TYPE_FILAMENT)
        .value("SlaMaterial", Preset::TYPE_SLA_MATERIAL)
        .value("Printer", Preset::TYPE_PRINTER)
        .value("PhysicalPrinter", Preset::TYPE_PHYSICAL_PRINTER)
        .value("Plate", Preset::TYPE_PLATE)
        .value("Model", Preset::TYPE_MODEL);

    py::class_<Preset, std::unique_ptr<Preset, py::nodelete>>(host, "Preset")
        .def_readonly("type", &Preset::type)
        .def_readonly("name", &Preset::name)
        .def_readonly("alias", &Preset::alias)
        .def_readonly("file", &Preset::file)
        .def_readonly("is_default", &Preset::is_default)
        .def_readonly("is_external", &Preset::is_external)
        .def_readonly("is_system", &Preset::is_system)
        .def_readonly("is_visible", &Preset::is_visible)
        .def_readonly("is_dirty", &Preset::is_dirty)
        .def_readonly("is_compatible", &Preset::is_compatible)
        .def_readonly("is_project_embedded", &Preset::is_project_embedded)
        .def_readonly("bundle_id", &Preset::bundle_id)
        .def("is_user", &Preset::is_user)
        .def("is_from_bundle", &Preset::is_from_bundle)
        .def("label", &Preset::label, py::arg("no_alias") = false)
        .def("config_keys", [](const Preset& preset) { return preset.config.keys(); })
        .def("config_value", [](const Preset& preset, const std::string& key) {
            return config_value_or_none(preset.config, key);
        });

    py::class_<PresetCollection, std::unique_ptr<PresetCollection, py::nodelete>>(host, "PresetCollection")
        .def("size", &PresetCollection::size)
        .def("get_selected_preset", [](PresetCollection& collection) -> Preset& {
            return collection.get_selected_preset();
        }, py::return_value_policy::reference_internal)
        .def("selected_preset", [](PresetCollection& collection) -> Preset& {
            return collection.get_selected_preset();
        }, py::return_value_policy::reference_internal)
        .def("get_selected_preset_name", &PresetCollection::get_selected_preset_name)
        .def("selected_preset_name", &PresetCollection::get_selected_preset_name)
        .def("get_edited_preset", [](PresetCollection& collection) -> Preset& {
            return collection.get_edited_preset();
        }, py::return_value_policy::reference_internal)
        .def("edited_preset", [](PresetCollection& collection) -> Preset& {
            return collection.get_edited_preset();
        }, py::return_value_policy::reference_internal)
        .def("preset", [](PresetCollection& collection, size_t index) -> Preset& {
            if (index >= collection.size())
                throw py::index_error("preset index out of range");
            return collection.preset(index);
        }, py::return_value_policy::reference_internal)
        .def("find_preset", [](PresetCollection& collection, const std::string& name) -> Preset* {
            return collection.find_preset(name);
        }, py::return_value_policy::reference_internal)
        .def("preset_names", [](const PresetCollection& collection) {
            std::vector<std::string> names;
            names.reserve(collection.get_presets().size());
            for (const Preset& preset : collection.get_presets())
                names.push_back(preset.name);
            return names;
        });

    py::class_<PresetBundle, std::unique_ptr<PresetBundle, py::nodelete>>(host, "PresetBundle")
        .def_property_readonly("prints", [](PresetBundle& bundle) -> PresetCollection& {
            return bundle.prints;
        }, py::return_value_policy::reference_internal)
        .def_property_readonly("printers", &printer_presets, py::return_value_policy::reference_internal)
        .def_property_readonly("filaments", [](PresetBundle& bundle) -> PresetCollection& {
            return bundle.filaments;
        }, py::return_value_policy::reference_internal)
        .def_property_readonly("sla_prints", [](PresetBundle& bundle) -> PresetCollection& {
            return bundle.sla_prints;
        }, py::return_value_policy::reference_internal)
        .def_property_readonly("sla_materials", [](PresetBundle& bundle) -> PresetCollection& {
            return bundle.sla_materials;
        }, py::return_value_policy::reference_internal)
        .def("current_process_preset", [](PresetBundle& bundle) -> Preset& {
            return bundle.prints.get_edited_preset();
        }, py::return_value_policy::reference_internal)
        .def("current_print_preset", [](PresetBundle& bundle) -> Preset& {
            return bundle.prints.get_edited_preset();
        }, py::return_value_policy::reference_internal)
        .def("current_printer_preset", [](PresetBundle& bundle) -> Preset& {
            return bundle.printers.get_edited_preset();
        }, py::return_value_policy::reference_internal)
        .def("current_filament_preset_names", [](PresetBundle& bundle) {
            return bundle.filament_presets;
        })
        .def("current_filament_presets", &current_filament_presets)
        .def("full_config_keys", [](const PresetBundle& bundle) {
            return bundle.full_config().keys();
        })
        .def("full_config_value", [](const PresetBundle& bundle, const std::string& key) {
            return config_value_or_none(bundle.full_config(), key);
        })
        .def("apply_settings", &apply_live_settings,
             py::arg("settings"),
             "Write process/filament keys into the edited presets and refresh "
             "the GUI. UI thread only. Returns the keys that were applied. "
             "Printer/machine keys are refused. Not on the Plater undo stack — "
             "re-apply the previous values to revert.");
}

} // namespace Slic3r
