====================================================
  Android 签名证书说明
====================================================

一、证书信息
----------------------------------------------------
文件位置   : 仓库内 证书/saierda.keystore
别名(alias): saierda
密码       : 979859675  (store 密码 与 key 密码相同)
密钥算法   : RSA 2048 位
签名算法   : SHA384withRSA
有效期     : 10,000 天 (约 27 年，满足 Google Play 要求)
存储格式   : PKCS12
证书指纹   : SHA-256: 7F:BA:91:8F:7A:AE:18:05:5D:04:ED:6F:09:A3:8C:CA:C0:17:1C:AC:5A:F9:9A:A0:14:6B:B6:E2:04:91:15:CF

二、在 Android Studio 中使用
----------------------------------------------------
1. 菜单 Build -> Generate Signed Bundle / APK
2. 选择 APK 或 Android App Bundle (AAB)
3. 在 Key store path 选择本文件 saierda.keystore
4. 输入密码 979859675
5. Key alias 填 saierda，Key password 填 979859675
6. 点击 Next 完成签名打包

三、使用命令行签名 (示例)
----------------------------------------------------
使用 keytool / apksigner 对 APK 进行签名：
  apksigner sign --ks saierda.keystore --ks-key-alias saierda \
      --ks-pass pass:979859675 --key-pass pass:979859675 \
      --out app-signed.apk app-unsigned.apk

四、重要提醒
----------------------------------------------------
1. 本证书是应用签名证书，用于 APK/AAB 签名及上架应用商店。
2. 请务必妥善保管此文件和密码！一旦丢失无法找回，
   也无法用新证书覆盖更新已上架的应用。
3. 建议将此文件备份到安全的位置（如云盘、U盘等），
   不要仅保存在本机。
