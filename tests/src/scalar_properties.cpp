#include "phpx_test.h"
#include <typephp_helper.h>
#include <cmath>

using namespace php;

static uint32_t scalarOffset(zend_class_entry *ce, const char *name) {
    auto *info = static_cast<zend_property_info *>(zend_hash_str_find_ptr(&ce->properties_info, name, strlen(name)));
    return info->offset;
}

TEST(scalar_properties, native_values_and_reference_destinations) {
    eval("class PhpxScalarReferenceTarget { public bool $flag = false; public float $ratio = 0.0; }");
    auto *ce = getClassEntrySafe("PhpxScalarReferenceTarget");
    Object object = newObject(ce);
    const auto flag = scalarOffset(ce, "flag"), ratio = scalarOffset(ce, "ratio");
    EXPECT_TRUE(typephp_write_bool_property(object, flag, ce, nullptr, true));
    EXPECT_DOUBLE_EQ(typephp_write_float_property(object, ratio, ce, nullptr, 2.5), 2.5);
    EXPECT_TRUE(object.attr(flag).toBool());
    EXPECT_DOUBLE_EQ(object.attr(ratio).toFloat(), 2.5);
    Reference flag_alias = object.attrRef("flag");
    Reference ratio_alias = object.attrRef("ratio");
    EXPECT_FALSE(typephp_write_bool_property(object, flag, ce, nullptr, false));
    EXPECT_DOUBLE_EQ(typephp_write_float_property(object, ratio, ce, nullptr, -0.0), 0.0);
    EXPECT_FALSE(flag_alias.toBool());
    EXPECT_TRUE(std::signbit(ratio_alias.toFloat()));
    EXPECT_EQ(Z_TYPE_P(OBJ_PROP(object.object(), flag)), IS_REFERENCE);
    EXPECT_EQ(Z_TYPE_P(OBJ_PROP(object.object(), ratio)), IS_REFERENCE);
}

TEST(scalar_properties, uninitialized_private_slots_keep_lexical_scope) {
    eval("class PhpxScalarPrivateTarget { private bool $flag; private float $ratio; public function read(): array { return [$this->flag, $this->ratio]; } }");
    auto *ce = getClassEntrySafe("PhpxScalarPrivateTarget");
    Object object = newObject(ce);
    const auto flag = scalarOffset(ce, "flag"), ratio = scalarOffset(ce, "ratio");
    EXPECT_TRUE(typephp_write_bool_property(object, flag, ce, ce, true));
    EXPECT_DOUBLE_EQ(typephp_write_float_property(object, ratio, ce, ce, -3.5), -3.5);
    Array values = object.call("read").toArray();
    EXPECT_TRUE(values.get(0).toBool());
    EXPECT_DOUBLE_EQ(values.get(1).toFloat(), -3.5);
}

TEST(scalar_properties, runtime_subclasses_dispatch_property_hooks) {
    eval(R"(
class PhpxScalarBase { public bool $flag = false; public float $ratio = 0.0; }
class PhpxScalarChild extends PhpxScalarBase {
    public bool $flag { set { $this->flag = !$value; } }
    public float $ratio { set { $this->ratio = $value * 2.0; } }
}
)");
    auto *base = getClassEntrySafe("PhpxScalarBase");
    auto *child = getClassEntrySafe("PhpxScalarChild");
    Object object = newObject(child);
    EXPECT_TRUE(typephp_write_bool_property(object, scalarOffset(base, "flag"), base, nullptr, true));
    EXPECT_DOUBLE_EQ(typephp_write_float_property(object, scalarOffset(base, "ratio"), base, nullptr, 2.5), 2.5);
    EXPECT_FALSE(object.getProperty("flag").toBool());
    EXPECT_DOUBLE_EQ(object.getProperty("ratio").toFloat(), 5.0);
}

TEST(scalar_properties, lazy_user_objects_initialize_before_write) {
    eval("class PhpxScalarLazyTarget { public bool $flag = false; public float $ratio = 0.0; }");
    Object object = eval(R"(
$GLOBALS['phpx_scalar_lazy_runs'] = 0;
return (new ReflectionClass(PhpxScalarLazyTarget::class))->newLazyGhost(function($object) {
    ++$GLOBALS['phpx_scalar_lazy_runs'];
    $object->flag = false;
    $object->ratio = 1.0;
});
)").toObject();
    auto *ce = getClassEntrySafe("PhpxScalarLazyTarget");
    EXPECT_TRUE(typephp_write_bool_property(object, scalarOffset(ce, "flag"), ce, nullptr, true));
    EXPECT_DOUBLE_EQ(typephp_write_float_property(object, scalarOffset(ce, "ratio"), ce, nullptr, 3.25), 3.25);
    EXPECT_EQ(eval("return $GLOBALS['phpx_scalar_lazy_runs'];").toInt(), 1);
    EXPECT_TRUE(object.getProperty("flag").toBool());
    EXPECT_DOUBLE_EQ(object.getProperty("ratio").toFloat(), 3.25);
}
