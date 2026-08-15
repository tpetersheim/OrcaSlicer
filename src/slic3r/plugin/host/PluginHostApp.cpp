#include "PluginHostBindings.hpp"

#include <libslic3r/Model.hpp>
#include <libslic3r/PresetBundle.hpp>
#include <slic3r/GUI/GUI.hpp>
#include <slic3r/GUI/GUI_App.hpp>
#include <slic3r/GUI/Plater.hpp>

#include <boost/log/trivial.hpp>

#include <memory>
#include <stdexcept>
#include <string>

namespace py = pybind11;

namespace Slic3r {
namespace {

GUI::Plater* current_plater()
{
    if (wxTheApp == nullptr)
        throw std::runtime_error("OrcaSlicer application is not initialized");

    GUI::Plater* plater = GUI::wxGetApp().plater();
    if (plater == nullptr)
        throw std::runtime_error("Plater is not available");

    return plater;
}

PresetBundle* current_preset_bundle()
{
    if (wxTheApp == nullptr)
        throw std::runtime_error("OrcaSlicer application is not initialized");

    PresetBundle* preset_bundle = GUI::wxGetApp().preset_bundle;
    if (preset_bundle == nullptr)
        throw std::runtime_error("Preset bundle is not available");

    return preset_bundle;
}

} // namespace

// Access to the live GUI application: the Plater and the module-level
// plater()/model()/preset_bundle() accessors. Everything here is owned by the
// app and only reachable once the GUI is up (the accessors throw before that).
void host_bindings::register_app(py::module_& host)
{
    py::class_<GUI::Plater, std::unique_ptr<GUI::Plater, py::nodelete>>(host, "Plater")
        .def("model", static_cast<Model& (GUI::Plater::*)()>(&GUI::Plater::model), py::return_value_policy::reference_internal)
        .def("is_project_dirty", &GUI::Plater::is_project_dirty)
        .def("is_presets_dirty", &GUI::Plater::is_presets_dirty)
        .def("inside_snapshot_capture", &GUI::Plater::inside_snapshot_capture)
        .def("take_snapshot", static_cast<void (GUI::Plater::*)(const std::string&)>(&GUI::Plater::take_snapshot),
             py::arg("name"),
             "Push an undo snapshot. UI thread only.")
        .def("undo", &GUI::Plater::undo, "Undo the last snapshot that modified the project. UI thread only.")
        .def("redo", &GUI::Plater::redo, "Redo. UI thread only.")
        .def("can_undo", &GUI::Plater::can_undo)
        .def("can_redo", &GUI::Plater::can_redo)
        .def("undo_label", [](GUI::Plater& plater) {
            std::string text;
            plater.undo_redo_topmost_string_getter(true, text);
            return text;
        }, "Name of the snapshot Ctrl+Z would restore, or empty.")
        .def("update", &GUI::Plater::update,
             py::arg("consider_update_flag") = false,
             py::arg("force_background_processing_update") = false,
             "Refresh the 3D scene and invalidate a stale slice.")
        // update() only refreshes the scene; with background processing off it
        // starts no slice at all, so a plugin that wants to check its own work
        // has nothing to check. reslice() is what the Slice button calls.
        .def("reslice", &GUI::Plater::reslice,
             "Start slicing the current plate, as the Slice button does. "
             "Returns immediately; slicing runs on the background process. "
             "UI thread only.")
        .def("is_slicing", &GUI::Plater::is_background_process_slicing,
             "True while the background slicing process is running.");

    host.def("call_after", [](py::object callback) {
        if (wxTheApp == nullptr)
            throw std::runtime_error("OrcaSlicer application is not initialized");
        // py::object must be destroyed with the GIL held. wx destroys the
        // CallAfter functor *after* the lambda returns, so drop the handle
        // inside the lambda rather than letting the capture's destructor run
        // without the GIL (that ACCESS_VIOLATIONed python312 during init).
        auto cb = std::make_shared<py::object>(std::move(callback));
        GUI::wxGetApp().CallAfter([cb]() mutable {
            py::gil_scoped_acquire acquire;
            try {
                (*cb)();
            } catch (const py::error_already_set& ex) {
                BOOST_LOG_TRIVIAL(error) << "orca.host.call_after callback failed: " << ex.what();
            }
            cb.reset();
        });
    }, py::arg("callback"),
       "Queue a Python callable on the UI thread. Safe to call from a worker.");

    host.def("plater", &current_plater, py::return_value_policy::reference);
    host.def("model", []() -> Model& {
        return current_plater()->model();
    }, py::return_value_policy::reference);
    host.def("preset_bundle", &current_preset_bundle, py::return_value_policy::reference);
    // UI language of the running app ("en_US", "ru_RU", ...), so plugins can
    // localize their own dialogs. The app config file that stores this value
    // is deny-listed by the audit hook (it sits next to cloud secrets), so a
    // read-only accessor is the supported way to get just the language.
    host.def("app_language", []() -> std::string {
        if (wxTheApp == nullptr)
            throw std::runtime_error("OrcaSlicer application is not initialized");
        return GUI::into_u8(GUI::wxGetApp().current_language_code_safe());
    });
}

} // namespace Slic3r
