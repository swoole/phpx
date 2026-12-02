#pragma once

#include "phpx_ext.h"

zend_result initializeExtensionRegistryFixture(int type, int module_number);
zend_result shutdownExtensionRegistryFixture(int type, int module_number);
