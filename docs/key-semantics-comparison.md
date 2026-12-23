# PHP 与 PHPX 的数组／对象键行为对比

核对日期：2026-12-02。PHP 原生行为以 PHP 8.4.14、8.5.7 为对照；PHPX 表格描述当前工作区，包含 resource／array／object 键修复。

PHPX 优先保持代码简洁和底层行为统一，在此基础上尽量兼容 PHP，不追求完整模拟诊断及边界行为。常规代码应使用 int/string 键。`Object::offset*()` 直接传递原始键给 PHP；null 写入追加的差异保留。

## PHP 原生行为

PHP 原生数组最终只存储 int 或 string 键。自定义 `ArrayAccess` 的四个 offset 方法接受 mixed；PHP 将原始键交给对象，由对象解释。

| 输入 key | PHP 原生数组 | 自定义 ArrayAccess 收到的参数 |
|---|---|---|
| `int 8` | 整数 `8` | 整数 `8` |
| 字符串 `"8"`、`"-8"` | 整数 `8`、`-8` | 原始字符串 |
| `"08"`、`"+8"`、`"-0"` | 原始字符串 | 原始字符串 |
| `"1.5"`、`"1e3"`、`" 8"` | 原始字符串 | 原始字符串 |
| 超出整数范围的数字字符串 | 原始字符串 | 原始字符串 |
| 浮点 `1.9`、`-1.9` | 向零截断为 `1`、`-1`；精度损失时发出 `E_DEPRECATED` | 原始 float |
| 浮点 `1.0` | 整数 `1`，无精度损失诊断 | float `1.0` |
| `true`、`false` | 整数 `1`、`0` | 原始 bool |
| `null` | 空字符串键 `""`；PHP 8.5 起发出 `E_DEPRECATED` | null |
| 空字符串 `""` | 空字符串键 | 空字符串 |
| resource，句柄为 `n` | 整数 `n`，发出 `E_WARNING` | 原始 resource |
| array | `TypeError` | 原始 array |
| object，包括可字符串化对象 | `TypeError`，不调用 `__toString()` | 原始 object |

只有格式正确且在整数范围内的整数字符串才会折叠为整数键，并非所有 `is_numeric()` 为 true 的字符串都会转换。

右列只描述回调参数。对象若将参数继续用作内部数组的键，就会在那一步触发原生数组规则。

## PHPX 当前原生数组行为

| 输入 key | PHPX 原生数组 | 与 PHP 的关系 |
|---|---|---|
| int / string | 整数键；合法整数字符串经 symtable 折叠，其他字符串保持原样 | 一致 |
| bool | 整数 `0/1` | 一致 |
| float | 向零截断为整数，不发出精度损失诊断 | 转换结果一致，省略 `E_DEPRECATED` |
| resource | **资源句柄整数**，不发出转换警告 | 本轮修复；转换结果一致，省略 `E_WARNING` |
| array | **抛出 TypeError**，不转换为字符串 | 本轮修复 |
| object，包括可字符串化对象 | **抛出 TypeError，不调用 `__toString()`** | 一致 |
| null 读取／存在性／删除 | 使用空字符串键，无 null offset 弃用诊断 | 键结果一致；未模拟 PHP 8.5 的弃用诊断 |
| **null 写入** | **追加到下一整数索引** | **有意区别于 PHP 写入空字符串键** |
| 空字符串 `""` | 空字符串键 | 一致 |

resource／array／object 修复覆盖 `Array::get/set/del`、`Variant::offsetGet/offsetExists/offsetSet/offsetUnset`、`item/itemRef` 及使用这些入口的 exists/unset 操作链。独立 Reference/Indirect 键同样生效，不新增模板重载或通用转换器。TypePHP 保证不产生嵌套包装；手工构造的 Indirect/Reference 嵌套属于未定义行为，不作为兼容或回归目标。

`Variant::offsetExists()` 对原生数组检查键是否存在，即使值为 null 也为 true；`php::exists()` 接近 PHP 的 `isset()`，还要求值非 null。不能将这两个 API 当成相同的存在性判断。

## PHPX 对象行为

`Object::offsetGet/offsetExists/offsetSet/offsetUnset(const Variant&)` 直接传入原始键，包括 bool、float、null、resource、array、object。本轮不修改这些方法，也不拒绝对象的 mixed offset。

`Variant` 的下列通用入口均已移除对象 bool/float 键的提前转换，按接收者类型分派：

| 入口，接收者为 ArrayAccess 对象 | bool 键 | float 键 | resource／array／object 键 |
|---|---|---|---|
| `Variant::offsetGet(const Variant&)` | 原始 bool | 原始 float | 原始键 |
| `Variant::offsetExists(const Variant&)` | 原始 bool | 原始 float | 原始键 |
| `Variant::offsetSet/offsetUnset(const Variant&)` | 原始 bool | 原始 float | 原始键 |
| `Variant::item/itemRef(const Variant&)` | 原始 bool | 原始 float | 原始键 |

C++ 原生 bool/double 实参可能直接匹配整数重载，与显式 `Variant(false)`、`Variant(1.9)` 的路径不同。当前未增加保留类型的模板重载；上表必须结合实参类型阅读，不能推广为全部调用点一致。

## 字符串接收者

PHPX 只允许按下标读取字符串字节。当 `Variant` 保存字符串时，调用 `offsetSet()`、
`item(key, true)` 或 `itemRef()` 会抛出 `Error`。下表仅说明 `Variant::item(key, false)` 的读取行为。

| key | PHP 字符读取 | PHPX 当前 item 字符路径 |
|---|---|---|
| int；整数字符串 `"1"`、`"01"`、`"+1"`、`"-1"` | 按整数位置访问，负数从末尾计数 | 使用现有整数位置路径 |
| float、bool、null | 转为整数位置，发出 `E_WARNING` | 转为整数位置，不模拟该转换警告 |
| 字符串 `"1.0"`、`"1.5"`、`"foo"` | 抛出 `TypeError` | 仍沿用更宽松的 `toInt()`，例如 `"foo"` 转为 0 |

以上代表值已在 PHP 8.4/8.5 实测；参见 [PHP 字符串字符访问](https://www.php.net/manual/en/language.types.string.php#language.types.string.substr)。

## null 追加与可写槽位

- `offsetSet(null, value)`、`Array::set(null, value)` 对原生数组表示追加，保留已有空字符串键。
- `item(null, true)`、`itemRef(null)` 获取追加槽位；`item(null, false)` 查询空字符串键。
- 删除 null 键使用空字符串键；追加位置来自内部下一整数索引，不是 `count()`。
- 对象追加通过 `offsetSet(null, value)` 交给对象处理；取得可写槽位仍受对象的引用返回协议约束。

## 依据与验证范围

- PHP 依据：[数组规则](https://www.php.net/manual/en/language.types.array.php)、[ArrayAccess](https://www.php.net/manual/en/class.arrayaccess.php)、[offsetSet 的 null 参数](https://www.php.net/manual/en/arrayaccess.offsetset.php)、[PHP 8.5 弃用说明](https://www.php.net/manual/en/migration85.deprecated.php)。PHP 代表类型已分别在 8.4.14、8.5.7 运行核对。
- PHPX 实现：[Array](../src/core/array.cc)、[Variant](../src/core/variant.cc)、[Object](../src/core/object.cc)。回归：[resource／array／object 键](../tests/src/array_special_keys.cpp)、[bool 键](../tests/src/array_bool_keys.cpp)。
- object 键修复扩展了原有回归：4 种非法键 × 3 种独立包装 × 12 个入口，验证 TypeError、数组保持原值及 `__toString()` 调用次数为零；对象接收者继续获得原始 mixed 键及可写引用。
- 最新 PHP 8.4 Debug ZTS 验证：162 项相关 GTest 全部通过，包含对象 offsetExists/item/itemRef 的 bool/float 键传递、独立 Reference/Indirect 键与接收者、回调次数及数组／字符串原行为。此前并行赋值优化引起的 `variant.item6` 失败在本轮也已通过。
- 对象 float `offsetExists` 及 bool/float `item/itemRef` 用例分别在修复前 SDK 上失败，修复后通过。C++ 原生 double 参数仍可能选择整数重载；此项修复针对显式 Variant 键，不新增模板重载。
- PHP 8.5 的两个核心源和新增测试、Nano 的两个核心源语法检查通过；未运行这两个环境的完整运行测试。
- 本文描述 SDK；不代表已对 TypePHP 的全部代码生成路径进行端到端验收。
