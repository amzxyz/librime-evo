# 弱拼写与运行时模糊音

## 拼写运算

`weak` 用于兜底简拼。普通音节图存在能覆盖同一段输入的更优路径时，声母拆分会让路。需要声母才能拼完时，`n + h + m` 这样的路径仍可用于组词。
`abbrev` 用于希望保留的缩写。完整拼写和缩写可以在同一张音节图里参与后续选词。两种规则每次派生的权重折扣都是 `log(0.5)`。

从上一版 EVO 迁移时，原 `abbrev` 规则改写为 `weak`，原 `weak` 规则改写为 `abbrev`。独立指令和 `derive` 的属性采用相同命名。更早的 `fuzz` 对应现在的 `abbrev`。`fuzzy` 仍由方案的模糊组开关控制，按来源的拼写类型和权重派生。

```yaml
- abbrev/^([a-z]).+([a-z])$/$1$2/
- weak/^([a-z]).+$/$1/
- fuzzy/^zh/z/z_zh
- fuzzy/^z(?!h)/zh/z_zh
- fuzzy/an$/ang/an_ang
- fuzzy/ang$/an/an_ang
```

模糊组 ID 由方案定义，内核不预设任何编码或语音关系。规则与普通转写规则一样按声明顺序执行；重叠规则不自动计算传递闭包。条件派生只能用于词典 Prism 编译，不用于只转换单个字符串的运行时 Projection。

## 方案声明

```yaml
runtime_settings:
  fuzzy_types:
    mode: multiple
    default: []
    values:
      - {value: z_zh, label: "z / zh"}
      - {value: an_ang, label: "an / ang"}
build:
  $example:
    type: dictionary
    prism:
      - fuzzy/^zh/z/z_zh
      - fuzzy/^z(?!h)/zh/z_zh
translator:
  dictionary: $example
  fuzzy: ${fuzzy_types}
```

每个 Prism 最多 16 个模糊组，由转写规则自动提取。翻译器引用普通多选变量（最多 16 个选项）；只有与当前 Prism 分组 ID 匹配的已选值才生效。label 只用于显示。具体规则由各方案自行声明，可参考 [拼音示例](fuzzy-pinyin.example.yaml)。

变量名由方案自由选择；本例使用 `fuzzy_types` 作为多选变量，默认全部关闭。普通 `switches` 的配置形式不变。自定义布尔、单选、多选可使用 `runtime_settings`；统一 API 参见 [前端接口](frontend-api.zh-CN.md)。

## Prism 存储

Prism 8.0 使用原来的 32 位描述符字段，现命名为 flags：

| 位 | 用途 |
| --- | --- |
| 0–3 | SpellingType |
| 4–19 | 模糊组需求 |
| 20–29 | 预留 |
| 30 | 纠错标记 |
| 31 | 预留 |

每个 Prism 按实际规则首次出现顺序分配 bit，并保存一份 ID 对照表；每条映射不重复保存组名。旧格式需要重新部署。单条描述符长度不变，但新增派生映射、组名会增加整体文件大小。

同一路径累加必需组；独立派生路径分别存储。仅当一个路径所需组是另一路径的子集且其他属性不劣时，才可去掉被支配路径。输入 zang 的示例：

| 原音节 | 所需组 |
| --- | --- |
| zang | 无 |
| zhang | z_zh |
| zan | an_ang |
| zhan | z_zh、an_ang |

运行时 `(required & enabled) == required` 才放行。无条件映射始终有效。启用组合首次使用时，为同一音节选出优先路径并保存描述符索引。后续查询直接读取选中的描述符。没有条件映射的 Prism 仍使用普通遍历路径。

## 持久化与运行时

`get_setting` / `select_setting` 获取或更换值列表。内核在 `user.yaml` 的 `var/type_groups/<schema_id>/fuzzy_types` 保存稳定 ID，不保存 bit 编号。显式空列表表示全部关闭。组删除或更名后，旧 ID 不再生效；重排列或改变显示名称不会改变用户选择。

运行时按当前词典的 Prism 把 ID 映射为启用掩码。同一 Prism 与掩码的只读视图可由多个翻译器或会话复用，活跃词典释放视图后即可回收。切换设置会刷新当前会话未确认部分，继续使用原有的 Prism 文件。

普通精确查词、补全、分词及辅助码匹配在读取映射时过滤。音节选择仍基于原生无条件映射的编译期严格子集索引；模糊音仅参与候选查询，不改变音节选择器的索引、选择协议及运行时算法。

## 验证范围

应覆盖独立组、组合组、替代路径、正常映射覆盖、简拼/纠错叠加、天然同码、补全、直接查词、辅助码、旧格式重新部署、空选择持久化、方案隔离及九键严格子集关系。磁盘写入沿用配置保存机制；整组值校验与替换不等于文件系统事务。
