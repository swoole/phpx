#pragma once

struct _zend_class_entry;

namespace php::detail {

// Process-lifetime state initialized centrally by php::request_init().
void initializeEmptyString() noexcept;
void initializeClosureCarrierHandlers() noexcept;
void freezeExtensionRegistries() noexcept;
bool extensionRegistriesFrozen();
// Called only during serialized module/class startup, before request threads.
bool initializeClassHandlerCaches(_zend_class_entry *ce);

} // namespace php::detail

namespace php::python {

void initializeNativeApi() noexcept;

} // namespace php::python
