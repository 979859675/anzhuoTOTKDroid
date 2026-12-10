# 账号服务器部署（hs.xzbbk.cn，宝塔面板）

这套代码是 0.4.2 登录功能的服务端：注册、登录、每次启动校验、登出、公告，外加一个网页后台。
客户端 **0.1.24 起走 `https://hs.xzbbk.cn/api.php?action=…`**（更早的版本还在旧域名，两边可以并行一段时间）。
第一次部署后请按第 6 节做一遍检查。

## 1. 宝塔里要有的环境

- PHP **8.0 或更高**，启用扩展 `pdo_mysql`（默认一般已开）。
- MySQL **8.0**。
- 站点 `hs.xzbbk.cn`，已申请 SSL 证书，强制 HTTPS。

## 2. 建数据库（导入现网数据）

1. 宝塔 → 数据库 → 添加数据库：名称 `totk_accounts`，用户 `totk_accounts`，设一个强密码（记下来）。字符集 `utf8mb4`。
2. 打开 phpMyAdmin，**先选中这个库**，导入仓库里的
   `peanuts/server/sed_2026-12-10_13-58-20_mysql_data_EH5M3.sql`。
   - 这是现网全量导出：全部账号、设备、注册口令和管理员都在里面；表结构已是最新，**不需要任何 migrate**。
   - 导出文件里没有 `USE` 语句，**选对库**再导入即可；MySQL 5.7 的导出 → 8.0 导入，兼容。
3. 导入后管理员已经存在（不会出现首访设置页），直接用**原管理员账户**登录 `admin.php`。
   只有全新的空库才会走第 5 节的首访设置。

## 3. 上传代码

把仓库里的 `peanuts/server/` 目录放到服务器上，**网站根目录指向 `server/public/`**（不要指向 `server/`，否则配置文件会被下载）。宝塔里：网站 → 设置 → 网站目录 → 运行目录，选 `/public`，或直接把网站根目录设成 `/www/wwwroot/hs.xzbbk.cn/public`。之后访问地址是 `https://hs.xzbbk.cn/admin.php`，不是 `/public/admin.php`。

```
server/
  src/common.php        （不要让外部访问，放在 public 外面）
  notice.json           （公告数据，web 根之外；后台「公告」卡片保存写这里）
  notice.example.json   （公告默认模板，仅供参考）
  config.example.php    （复制成 config.php 再填）
  config.php            （只在服务器上，不进 Git）
  sed_2026-12-10_13-58-20_mysql_data_EH5M3.sql   （第 2 节导入用）
  public/api.php        （App 访问：/api.php?action=…）
  public/admin.php      （网页后台：/admin.php）
```

`src/`、`config.php`、`notice.json` 都在 `public/` 的**上一级**，只有 `public/` 对外可见。`public/api.php` 通过 `../src/common.php` 读取代码，`common.php` 通过 `../config.php` 读取配置，所以 `config.php` 必须正好放在 `server/config.php`。

**以后更新代码重新上传时，跳过服务器上的 `config.php` 和 `notice.json`——那是运行数据，覆盖会丢配置和公告。**

## 4. 写配置

`config.php` 必须是下面这种格式：第一行是 `<?php`，中间用 `return [ ... ];` 返回配置数组。**少了 `return`，或者前面有空行、文字，都会报错。**（报错 `cfg(): Return value must be of type array, int returned` 就是这个原因。）

复制 `config.example.php` 为 `config.php`，只需要改数据库密码：

- `db.pass`：第 2 步的数据库密码。

`max_devices`（每账号设备数，默认 2）和 `token_days`（登录有效天数，默认 30）可以按需改。后台的管理员不在配置文件里设置。

`lib_key`（游戏核心库的解密密钥，64 位十六进制）必须和本仓库 secret `ANDROID_LIB_KEY`（Settings → Secrets and variables → Actions）的值一模一样。改成你自己的值（不要用示例里的 `CHANGE_ME_64_HEX`）；没设好的话，应用会因为拿不到密钥而无法启动游戏。

## 5. 管理员

按第 2 节导入数据后，管理员已存在，直接在 `https://hs.xzbbk.cn/admin.php` 登录即可（用户名和密码是导入前那套）。
只有全新的空库：第一次打开时，页面会让你输入一个账户和密码，输入的这个账户就是管理员。**这一步没有任何人拦截：部署好以后马上打开一次完成设置，避免别人先于你设置。**

进后台后，在“注册口令”里添加口令（8–64 位）。可以同时添加多个口令，用户注册时输入其中任意一个启用的口令即可。**没有启用的口令时，注册是关闭的。** 口令在后台明文显示，后台会统计每个口令下注册了多少人；停用或删除口令后，该口令不能再用于注册，已注册的账号不受影响。

后台还可以：禁用或启用账号、清空某账号的设备绑定（用户换手机时用）、编辑登录后弹的公告（见第 8 节）。

## 6. 上线前检查（curl 测试）

把 `USER`、`PASS`、`PHRASE` 换成真实值，设备 id 随便一个 16 位以上的字符串：

```
# 注册（PHRASE 是后台设的注册口令）
curl -s -X POST 'https://hs.xzbbk.cn/api.php?action=register' \
  -d '{"username":"test01","password":"test123","passphrase":"PHRASE"}'
# 期望：{"ok":true}

# 登录（得到 token）
curl -s -X POST 'https://hs.xzbbk.cn/api.php?action=login' \
  -d '{"username":"test01","password":"test123","device_id":"devicetest000000001"}'
# 期望：{"ok":true,"token":"64位十六进制","username":"test01"}

# 校验（把上一步的 token 填进去）
curl -s -X POST 'https://hs.xzbbk.cn/api.php?action=check' \
  -d '{"device_id":"devicetest000000001","token":"TOKEN"}'
# 期望：{"ok":true}

# 公告（登录态才有；notice.enabled=false 就是没开公告）
curl -s -X POST 'https://hs.xzbbk.cn/api.php?action=notice' \
  -d '{"device_id":"devicetest000000001","token":"TOKEN"}'
# 期望：{"ok":true,"notice":{...}}
```

再用两个不同的设备 id 登录第 3 次，应得到 `{"ok":false,"error":"device limit"}`（HTTP 403）。

确认 `https://hs.xzbbk.cn/src/common.php`、`https://hs.xzbbk.cn/config.php` 和 `https://hs.xzbbk.cn/notice.json` 访问不到（应为 404）。

测完在后台删掉测试账号。

## 7. 接口说明（给客户端）

所有接口都是 `POST`，请求体是 JSON。

| action | 请求字段 | 成功返回 | 常见错误 |
|---|---|---|---|
| `register` | `username`, `password`, `passphrase` | `{"ok":true}` | 503 注册关闭，401 口令错，409 用户名已占用 |
| `login` | `username`, `password`, `device_id` | `{"ok":true,"token","username"}` | 401 账号或密码错，403 设备数已满或账号被禁用 |
| `check` | `device_id`, `token` | `{"ok":true}` | 401 未登录或已过期，403 被禁用 |
| `notice` | `device_id`, `token` | `{"ok":true,"notice":{...}}` | 401 未登录或已过期 |
| `logout` | `device_id`, `token` | `{"ok":true}` | — |
| `libkey` | `device_id`, `token` | `{"ok":true,"key"}` | 401 未登录或已过期，403 被禁用，503 服务器没设 `lib_key` |

用户名 3–20 位（字母、数字、下划线）；密码 6–72 字节；设备 id 16–64 位（字母、数字、`_`、`-`）。
`notice` 只在登录后由 App 拉取（失败静默，不影响进游戏）。

## 8. 公告系统（App 登录后弹窗）

- **后台**：`admin.php` 里的「公告」卡片，和账号后台同一套登录与 CSRF 保护。可编辑：总开关、编号、标题、频率（仅一次 / 每天 N 次 / 每次启动）、最低版本、正文（富文本编辑器）、更新提示（开关、强制、版本、下载地址、说明）、停止维护（开关、是否拦截、正文）。
- **数据**：保存写入 `server/notice.json`（web 根之外，直接访问是 404）。文件不存在时不弹任何东西。
- **优先级**：停止维护（拦截）> 强制更新 > 更新提示 > 普通公告；频率由客户端本地计数，**改编号 = 重新计数**。
- **更新提示的下载地址**默认指向 `https://hs.xzbbk.cn/StarWarPeanuts-<版本>.apk`；**每次发版后把新 APK 传一份到站点根目录**（只发 GitHub Release 不会自动出现在这里）。
- 富文本编辑器从 jsDelivr 加载（CSP 已放行）；CDN 临时不可用时正文退回纯文本源码编辑，照常保存。

## 9. 安全说明

- 密码和 token 都只存哈希；数据库里没有明文。
- 登录失败会停一秒，减缓暴力尝试。这只是基础防护，不是完整的限流。
- 后台用 Cookie（HttpOnly、Secure、SameSite=Strict）和 CSRF 令牌保护；管理员密码只以哈希保存。
- 首次设置管理员没有额外的口令保护，部署后请立即完成设置（导入现网数据的部署没有这一步，直接登录）。
- 客户端代码是公开仓库的一部分，任何人都能读到校验流程。服务器校验能挡住“只改客户端就进去”，挡不住“有决心的人直接抓包/改代码绕过”。
