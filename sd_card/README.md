# SD 卡内容 / SD card payload

将本目录下的所有内容复制到 SD 卡根目录。卡可以是 FAT32 或 exFAT，建议 8 GB 以上。

```text
/ (SD 根目录)
├── fonts/
│   └── full.ttf             完整 CJK TTF 字库（Noto Sans SC，约 8 MB）
├── ime/
│   ├── char_dict.txt        拼音 -> 常用单字
│   ├── phrase_dict.txt      拼音 -> 词组（8000 条）
│   ├── assoc.txt            字 -> 联想词
│   └── shuangpin_xiaohe.txt 小鹤双拼编码表
└── Music/
    └── Netease_Download/    下载目录（程序会自动创建）
```

## 说明

- 固件内置 16px 常用汉字字库 + 2bpp 扩展字库，拔掉 SD 卡仍可显示常用中文、日文假名、韩文、俄文和常见符号。
- 如果检测到 `fonts/full.ttf`，LVGL 通过 TinyTTF 按需加载完整字库；否则使用 Flash 内置常用+扩展字库。
- 旧版 `full_cjk_16.bin` 不再使用；它的 LVGL 二进制格式在部分版本上会错位/乱码，已改为 TTF + TinyTTF。
- 中文输入法词库全部来自 `ime/`。没有 SD 卡时仍可输入英文，但拼音候选/词组/联想不可用。
- `char_dict.txt` 格式：`拼音<TAB>候选字`，例如：
  ```text
  ni	你尼呢泥拟
  hao	好号浩豪
  ```
- `phrase_dict.txt` 格式：`连续拼音<TAB>词组`，例如：
  ```text
  nihao	你好
  zhoujielun	周杰伦
  ```
- `assoc.txt` 格式：`首字<TAB>联想词1,联想词2,...`。
- `shuangpin_xiaohe.txt` 格式：`两键编码<TAB>完整拼音`。
- 下载会写入 `Music/Netease_Download/`，文件名格式为 `艺术家 - 歌名.flac/mp3`，并生成同名 `.lrc` 和 `.jpg`。
- 不要在设备写入时拔卡。建议首次使用前在电脑上备份词库和字库。

## 重新生成（可选）

- Flash 常用字库用 `lv_font_conv --format lvgl --size 16 --bpp 4` 生成 C 文件。
- SD 完整字库直接放 `full.ttf`，不需要转换。
- 词库可由「中文词表 + pinyin-pro」生成，保持 UTF-8、Tab 分隔即可。
