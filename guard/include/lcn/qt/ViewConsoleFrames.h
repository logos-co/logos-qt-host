#pragma once
// A view's console calls always have a JavaScript frame under them.
//
// Qt's console.count, assert, trace, profile and profileEnd read the calling JavaScript frame without
// checking that there is one (qqmlbuiltinfunctions.cpp, ConsoleObject::method_*): at 6.10.2, and at
// 6.12.1 still (each case below rerun with Qt's own qml tool). Qt calls a function itself, with no frame,
// in three ways a view controls: Qt.callLater(console.count, "x"), a signal connected straight to it
// (`timer.triggered.connect(console.count)`), and a promise's then.
// The process then dies of a null read: the embedder's, when it shows the view itself (Basecamp on the
// Mac and Windows); a view host's on Linux.
//
// configure() calls this for each view's engine. Each function member of that engine's console becomes
// a function of the embedder's own with the same name. Called from JavaScript, it calls Qt's member at
// once, so the file, line and stack Qt reads are the caller's, as before. Called by Qt with no frame,
// it calls Qt's member through a one-line JavaScript function named "lcn-console-frame" (Qt
// makes the name the URL file:lcn-console-frame), whose frame is then the caller's. Qt locks the
// console (ExecutionEngine::lockObject: every member read-only, not configurable): the swap writes
// each member's slot through QtQml's private API, and a view still cannot replace a member, nor reach
// Qt's own.
//
// Not covered: a Qt.binding() that a built-in Qt calls itself assigns to a property
// (`Qt.callLater(Object.assign, item, {width: Qt.binding(f)})`) reads the missing frame the same way
// (QQmlBindingFunction::currentLocation), and is not a console member. Nor a WorkerScript's engine:
// any view can make one (`import QtQml` is enough), and `Promise.resolve("x").then(console.count)` in
// the worker's script ends the process the same way, on the worker's thread (Qt 6.10.2, and 6.12.1
// still). Qt makes a worker's engine itself, on that thread, and runs its script at once: the embedder has
// no place to swap that console's members first. Both wait for Qt's fix.
//
// QtQml's private API (qv4engine_p.h, qv4object_p.h, qv4functionobject_p.h), re-checked on a Qt
// upgrade: view_console_test fails when this no longer holds.

class QQmlEngine;

namespace lcn::qt::sandbox {

// Swaps the members of `engine`'s console. Once per engine, before the view loads.
void giveConsoleCallsAFrame(QQmlEngine* engine);

// Whether `engine`'s console members are the embedder's (tests).
bool consoleCallsHaveAFrame(QQmlEngine* engine);

// Returns true if `engine`'s V4 execution engine currently has an active JavaScript stack frame on
// the calling thread's C++ stack (detects `processEvents()` and AppKit tracking loops that nest at
// `QThread::loopLevel() == 1`, so Form B withdraw defers engine teardown safely) [G1109, G1224].
bool hasActiveJsFrame(const QQmlEngine* engine);

}  // namespace lcn::qt::sandbox
