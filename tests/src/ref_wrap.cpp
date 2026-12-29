#include "phpx_test.h"
#include "typephp_helper.h"

using namespace php;

TEST(ref_wrap, foreach_commits_the_array_value_without_rebinding_the_source) {
    for (bool explicit_commit : {false, true}) {
        Variant source = Array{1, 2};
        Reference alias = source.toReference();
        {
            RefWrap<Array> wrap(alias);
            ForeachIterator iterator(wrap.typed(), true);
            Reference value;
            while (iterator.nextValueRef(value)) {
                value.addAssign(Variant(3));
            }
            ASSERT_TRUE(wrap.typed().isReference());
            if (explicit_commit) {
                wrap.commit();
                EXPECT_EQ(wrap.ref().reference(), alias.reference());
            }
        }
        ASSERT_TRUE(source.isArray());
        EXPECT_EQ(source.item(0, false).toInt(), 4);
        EXPECT_EQ(source.item(1, false).toInt(), 5);
    }
}

TEST(ref_wrap, string_writeback_does_not_adopt_the_proxy_reference) {
    for (bool explicit_commit : {false, true}) {
        Variant source("old");
        Reference alias = source.toReference();
        {
            RefWrap<String> wrap(alias);
            Reference proxy = wrap.typed().toReference();
            proxy = Variant("new");
            ASSERT_TRUE(wrap.typed().isReference());
            if (explicit_commit) {
                wrap.commit();
                EXPECT_EQ(wrap.ref().reference(), alias.reference());
            }
            proxy = Variant("later");
        }
        ASSERT_TRUE(source.isString());
        EXPECT_EQ(source.toStdString(), explicit_commit ? "new" : "later");
    }
}
