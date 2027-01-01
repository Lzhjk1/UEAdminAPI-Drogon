# API Reference Documentation

## 1. 概览 (Overview)

本文档详细描述了 UEAdminAPI 的接口定义、参数说明及返回格式。

### 1.1 基础信息
- **协议**: HTTP/HTTPS
- **数据格式**: JSON
- **字符编码**: UTF-8
- **时间字段**: 形如 `2026-10-28 10:33:03`，字符串不带时区后缀，内容已经是**北京时间（Asia/Shanghai）**。
  服务端库里是 `timestamptz`（UTC 存储），查询时用 `AT TIME ZONE 'Asia/Shanghai'` 转换后返回，客户端不要再二次加减时区。

### 1.2 认证方式 (Authentication)
大多数接口需要鉴权，鉴权方式为在 HTTP Header 中添加 `Authorization` 字段。
- **Header**: `Authorization: Bearer <token>`
- **FlashToken**: 部分接口（如 `LoginByFlashToken`）使用 `AuthorizationFlashToken` 头。
- **ActionToken**: 部分高危操作（如修改敏感信息、注销、绑定解绑第三方、验证码登录等）还需要在 HTTP Header 中添加 `X-Action-Token` 字段。

### 1.3 响应格式 (Response Format)

#### 标准响应 (Standard Response)
绝大多数接口使用统一的响应格式：
```json
{
  "code": 0,          // 状态码，0 表示成功，非 0 表示错误
  "msg": "success",   // 提示信息
  "data": { ... }     // 业务数据
}
```
错误码定义请参考 [API_Error_Codes.md](API_Error_Codes.md)。

#### GitLab 模块响应 (GitLab Response)
GitLab 相关接口目前使用独立的响应格式：
```json
{
  "success": true,    // true/false
  "message": "...",   // 错误信息
  "data_field": ...   // 业务字段，如 gitlabId
}
```

---

## 2. 认证模块 (Authentication)

### 2.1 登录 (Login)

#### 2.1.1 账号密码登录
- **URL**: `/api/user/login/pwd`
- **Method**: `GET`
- **Params**:
  - `userName` (string, required): 用户名
  - `passWord` (string, required): 密码
- **Response**:
  ```json
  {
    "code": 0,
    "msg": "登录成功",
    "data": {
      "id": 1,
      "token": "eyJhbGci...",
      "flashToken": "eyJhbGci..."
    }
  }
  ```

- 试用或付费到期仍正常签发 Token；登录后 `/api/me/bootstrap` 返回 `subscription.active=false`，
  客户端按免费版降级（每月 100 积分，云/子账号暂停，保留基础 CAD 与本地工程）。
  密码、邮箱/手机验证码、第三方、设备流、FlashToken 自动登录均适用，详见 `docs/试用与订阅.md`。

#### 2.1.2 邮箱验证码登录
- **URL**: `/api/user/login/email`
- **Method**: `GET`
- **Headers**:
  - `X-Action-Token`: (Required) 操作授权令牌，通过 `/api/user/action_token/anonymous` (mfaType: "Login") 获取
- **Description**: `X-Action-Token` 绑定了申请时的 `target`，此处 `email` 必须与申请匿名 ActionToken 时使用的 `target` 一致（邮箱大小写不敏感）。
- **Params**:
  - `email` (string, required): 邮箱地址
- **Response**:
  ```json
  {
    "code": 0,
    "msg": "登录成功",
    "data": {
      "id": 1,
      "token": "eyJhbGci...",
      "flashToken": "eyJhbGci..."
    }
  }
  ```

#### 2.1.3 手机验证码登录
- **URL**: `/api/user/login/phone`
- **Method**: `GET`
- **Headers**:
  - `X-Action-Token`: (Required) 操作授权令牌，通过 `/api/user/action_token/anonymous` (mfaType: "Login") 获取
- **Description**: `X-Action-Token` 绑定了申请时的 `target`，此处 `phone` 必须与申请匿名 ActionToken 时使用的 `target` 一致。
- **Params**:
  - `phone` (string, required): 手机号
- **Response**:
  ```json
  {
    "code": 0,
    "msg": "登录成功",
    "data": {
      "id": 1,
      "token": "eyJhbGci...",
      "flashToken": "eyJhbGci..."
    }
  }
  ```

#### 2.1.4 FlashToken 登录
- **URL**: `/api/user/login/flashtoken`
- **Method**: `GET`
- **Headers**:
  - `AuthorizationFlashToken`: FlashToken 字符串
- **Response**:
  ```json
  {
    "code": 0,
    "msg": "刷新成功",
    "data": {
      "id": 1,
      "token": "eyJhbGci...",
      "flashToken": "eyJhbGci..."
    }
  }
  ```

#### 2.1.5 验证 FlashToken
- **URL**: `/api/user/token/verify/flash`
- **Method**: `GET`
- **Params**:
  - `flashToken` (string, required): FlashToken 字符串
- **Description**: 验证 FlashToken 是否有效。
- **Response**:
  ```json
  {
    "code": 0,
    "msg": "FlashToken验证成功",
    "data": {
      "userId": 1,
      "tokenType": "flashToken",
      "status": 123
    }
  }
  ```

#### 2.1.6 验证 AuthToken
- **URL**: `/api/user/token/verify/auth`
- **Method**: `GET`
- **Params**:
  - `token` (string, required): AuthToken 字符串
- **Description**: 验证 AuthToken 是否有效。
- **Response**:
  ```json
  {
    "code": 0,
    "msg": "Token验证成功",
    "data": {
      "userId": 1,
      "tokenType": "token",
      "status": 123
    }
  }
  ```

#### 2.1.7 获取个人信息
- **URL**: `/api/user/self`
- **Method**: `GET`
- **Headers**:
  - `Authorization`: Token
- **Response**:
  ```json
  {
    "code": 0,
    "data": {
        "configured_third_platform_name": [],
        "created_at": "20260331 10:01:45",
        "email": "everspace@qq.com",
        "gitlab_token": "glpat-xxxxxxxxxxxxxxxxx",
        "id": 33,
        "sex": "man",
        "tel": "",
        "userName": "TestAccount",
        "userNick": "TestAccount"
    },
    "msg": "success"
  }
  ```

#### 2.1.8 注销登录
- **URL**: `/api/user/logout`
- **Method**: `POST`
- **Headers**:
  - `Authorization`: Token (需要注销的 Token)
- **Response**:
  ```json
  {
    "code": 0,
    "msg": "注销成功",
    "data": null
  }
  ```

### 2.2 注册 (Register)

#### 2.2.1 账号注册 (通用)
- **URL**: `/api/user/create`
- **Method**: `POST`
- **Headers**:
  - `X-Action-Token`: (Required) 操作授权令牌，通过 `/api/user/action_token/anonymous` (mfaType: "Register") 获取
- **Description**: `X-Action-Token` 绑定了申请时的 `target`，请求体中的 `email` 或 `phone/tel` 需与该 `target` 一致。注册成功后会尝试联动在 GitLab 创建账号、加入默认项目并签发令牌；若 GitLab 暂不可用或联动步骤失败，**不会阻塞注册**，失败断点会记录到 `gitlab_sync_task` 数据表等待后续恢复。
- **Content-Type**: `application/json`
- **Body**:
  ```json
  {
    "username": "user1",       // (Required) 用户名
    "password": "pwd",         // (Required) 密码
    "email": "test@ex.com",    // (Required if phone missing) 邮箱
    "phone": "13800000000",    // (Required if email missing) 手机号
    "nickname": "Nick",        // (Optional) 昵称
    "privilege": "User",       // (Optional) 权限, 默认 User
    "isMale": "true",          // (Optional) 性别, 默认 true
    "third_platform_name": "", // (Optional) 第三方平台名称
    "third_code": "",          // (Required if platform set) 第三方 Code
    "third_verifyCode": ""     // (Required if platform set) 第三方 VerifyCode
  }
  ```
- **Response**:
  ```json
  {
    "code": 0,
    "msg": "创建用户成功",
    "data": {
      "userId": 2,
      "gitlabSynced": true
    }
  }
  ```

#### 2.2.2 手机快速注册
- **URL**: `/api/user/create/phone?phone={phone}`
- **Method**: `POST`
- **Headers**:
  - `X-Action-Token`: (Required) 操作授权令牌，通过 `/api/user/action_token/anonymous` (mfaType: "Register") 获取
- **Description**: `X-Action-Token` 绑定了申请时的 `target`，此处 `phone` 必须与申请匿名 ActionToken 时使用的 `target` 一致。
- **Params**:
  - `phone` (string, required): 手机号
- **Response**:
  ```json
  {
    "code": 0,
    "msg": "注册成功, 请尽快修改您的密码",
    "data": {
      "username": "...",
      "password": "..."
    }
  }
  ```

#### 2.2.3 邮箱快速注册
- **URL**: `/api/user/create/email?email={email}`
- **Method**: `POST`
- **Headers**:
  - `X-Action-Token`: (Required) 操作授权令牌，通过 `/api/user/action_token/anonymous` (mfaType: "Register") 获取
- **Description**: `X-Action-Token` 绑定了申请时的 `target`，此处 `email` 必须与申请匿名 ActionToken 时使用的 `target` 一致。
- **Params**:
  - `email` (string, required): 邮箱
- **Response**:
  ```json
  {
    "code": 0,
    "msg": "注册成功, 请尽快修改您的密码",
    "data": {
      "username": "...",
      "password": "..."
    }
  }
  ```

#### 2.2.4 检查用户是否存在
- **URL**: `/api/user/check_exist?target={target}`
- **Method**: `GET`
- **Headers**:
  - `Authorization`: Token
- **Params**:
  - `target` (string, required): 邮箱或手机号
- **Response**:
  ```json
  {
    "code": 0,
    "msg": "用户已存在" / "用户不存在",
    "data": {
      "exist": true / false
    }
  }
  ```

### 2.3 验证码 (Verification Code)

#### 2.3.1 发送验证码
- **URL**: `/api/user/mfa`
- **Method**: `GET`
- **Params**:
  - `target` (string, required): 邮箱或手机号
  - `type` (string, required): 类型 (通常由后端自动识别，但参数名为 type)
- **Response**:
  ```json
  {
    "code": 0,
    "msg": "验证码发送成功.",
    "data": null
  }
  ```

#### 2.3.2 检查验证码
- **URL**: `/api/user/mfa/check`
- **Method**: `GET`
- **Params**:
  - `target` (string, required): 邮箱或手机号
  - `mfaCode` (string, required): 验证码
  - `type` (string, required): 类型，需与发送验证码时的类型一致
- **Description**: 仅检查验证码是否正确，但不消耗该验证码，后续操作依然可以使用此验证码。
- **Response**:
  ```json
  {
    "code": 0,
    "msg": "验证码正确",
    "data": null
  }
  ```

---

## 3. 用户管理 (User Management)

### 3.1 更新用户信息
- **URL**: `/api/user/update`
- **Method**: `POST`
- **Headers**: 
  - `Authorization`: Bearer Token
  - `X-Action-Token`: (Required) 操作授权令牌，通过 `/api/user/action_token` (mfaType: "ModifyUser") 获取
- **Body**:
  ```json
  {
    "username": "new_name",          // (Optional)
    "nickname": "new_nick",          // (Optional)
    "email": "new@ex.com",           // (Optional)
    "tel": "139...",                 // (Optional)
    "newMfaCode": "...",             // (Required if email/tel changed or unbind) 新邮箱/手机的验证码或解绑操作对应的验证码
    "unbindEmail": "false",          // (Optional) 是否解绑邮箱
    "unbindPhone": "false",          // (Optional) 是否解绑手机
    "isMale": "false",               // (Optional)
    "user_password": "..."           // (Optional)
  }
  ```
- **Response**:
  ```json
  {
    "code": 0,
    "msg": "更新成功",
    "data": null
  }
  ```

### 3.2 删除用户
- **URL**: `/api/user/delete`
- **Method**: `DELETE`
- **Headers**: 
  - `Authorization`: Bearer Token
  - `X-Action-Token`: ActionToken (需先通过 `/api/user/action_token` 获取)
- **Description**: 删除当前登录用户。需要先获取 `Action_DeleteUser` 类型的 ActionToken。用户的基本信息将被移动到 `user_deleted` 表中进行软删除，而第三方、GitLab 等关联信息将被彻底删除。
- **Response**:
  ```json
  {
    "code": 0,
    "msg": "删除成功",
    "data": null
  }
  ```

### 3.3 获取操作授权令牌 (ActionToken)
#### 3.3.1 获取操作授权令牌 - 登录后
- **URL**: `/api/user/action_token`
- **Method**: `GET`
- **Headers**: `Authorization`
- **Params (Query)**:
  - `mfaType` (string, required): 业务类别，如 "DeleteUser", "Unbind", "ModifyUser", "ThirdPartyBind"
  - `mfaCode` (string, optional): MFA 验证码 (如果用户绑定了邮箱或手机号则必填)
  - `target` (string, optional): 验证码发送的目标(邮箱/手机) (如果用户绑定了邮箱或手机号则必填)
- **Description**: 为高危操作（如删除用户、解绑第三方账号等）申请一个一次性的不透明随机 Token。如果用户未绑定邮箱或手机号，无需提供 `mfaCode` 和 `target`。该 Token 的有效期为 5 分钟。
- **Response**:
  ```json
  {
    "code": 0,
    "msg": "ActionToken 颁发成功",
    "data": {
      "actionToken": "...",
      "mfaType": "...",
      "expiresIn": 300
    }
  }
  ```

#### 3.3.2 获取操作授权令牌 - 登录前 (匿名)
- **URL**: `/api/user/action_token/anonymous`
- **Method**: `GET`
- **Params (Query)**:
  - `mfaType` (string, required): 业务类别，必须为 "Login", "Register", "LoginOrRegister", 或 "ResetPassword"
  - `mfaCode` (string, required): MFA 验证码
  - `target` (string, required): 验证码发送的目标(邮箱/手机)
- **Description**: 在未登录状态下（如登录、注册前）验证手机/邮箱验证码，并获取 ActionToken。获取的 Token 与 `userId = -1` 绑定，并绑定到本次传入的 `target`；后续受保护接口中提交的目标值必须与该 `target` 一致。
- **Response**: 同上。

---

## 4. 第三方登录 (Third-Party Login)

### 4.1 获取授权 URL
- **URL**: `/api/third/authorization_url`
- **Method**: `GET`
- **Params**:
  - `platform` (string, required): 平台名称 (目前有 `qq`, `wechat` 两个平台)
  - `ueadmin_state` (string, optional): 设备登录会话 state。当从 `/login` 设备登录页发起第三方登录时传入；服务端会**把设备 state 记在该次第三方登录会话里**（`ThirdPartyLoginValue.deviceState`），第三方回调时按 `code` 反查，据此跳转回 loopback `redirect_uri`。不传则保持旧版 ueclient 兼容流程。
    > 注意：设备 state **不会**被追加到 `authorizationUrl` 上。第三方平台回调只带回 `code` 和 `state`（`redirect_uri` 也是固定值），任何附加的自定义 query 参数都会被平台丢弃，所以只能存在服务端。
- **Response**:
  ```json
  {
    "code": 0,
    "msg": "success",
    "data": {
      "authorizationUrl": "https://graph.qq.com/oauth2.0/authorize?...&state=<code>",
      "code": "...",                     // 临时会话 Code (用于后续接口，同时作为 OAuth 的 state)
      "verifyCode": "...",               // 临时会话 VerifyCode (用于后续接口)
      "state": "...",                    // 设备登录 state（仅传入 ueadmin_state 时返回）
      "appId": "...",                    // 第三方平台 appid（公开值），供登录页在页内渲染二维码
      "redirectUri": "https://..."       // 第三方回调地址，wxLogin.js 需要它
    }
  }
  ```
- **Description**: 获取第三方登录的授权地址。返回的 `code` 和 `verifyCode` 必须保存，用于后续的 `login/check`, `bind`, `register` 等接口。客户端应引导用户在浏览器中打开 `authorizationUrl`。
  - 登录页在**页内**渲染二维码时用 `appId` + `redirectUri` + `code`（作为 `state`）实例化微信官方 `wxLogin.js`；`authorizationUrl` 作为降级跳转地址。
  - `clientSecret` 属机密，任何情况下都不会经接口返回。
- **错误码**:
  - `-501` 不支持的第三方平台
  - `-701` `ueadmin_state` 不存在、已过期或已消费（由 `DeviceLoginOptional` 过滤器返回）

### 4.2 登录回调 (Callback)
- **URL**: `/api/third/{platform}`
- **Method**: `GET`
- **Params**:
  - `code`: OAuth 授权码
  - `state`: OAuth 状态码（即 4.1 返回的临时会话 `code`；服务端据此反查该次登录会话，包括其中记录的设备登录 state）
- **Description**: 第三方平台授权完成后重定向回来的地址。通常由浏览器自动访问。服务器接收到此请求后，会将 OAuth 信息与 4.1 中生成的临时会话关联。
  - 该次登录由设备登录页发起（4.1 传了 `ueadmin_state`）且对应设备会话存在 loopback `redirect_uri` 时：
    - 该第三方账号**已绑定**本地用户 → 把 `userId` 写回设备会话，渲染 `login_redirect.csp` 跳转到该 loopback 地址（**仅通知，不传 token**），客户端随后用 `/api/oauth2/login/check` 取 token；
    - **未绑定**（或回调本身未完成/已过期）→ 渲染 `third_party_unbound.csp` 提示页并**不跳转**。跳了会让浏览器显示"验证成功"而客户端永远等不到 token。
  - 不带 `ueadmin_state` 时保留旧行为：跳转 `ueloginreturn://success?state=<第三方state>`（PDMS / 旧 ueclient 依赖此行为）。

### 4.3 验证登录 (Check Login Status)
- **URL**: `/api/third/login/check`
- **Method**: `GET`
- **Params**:
  - `platform` (string, required): 平台名称
  - `code` (string, required): 4.1 接口返回的 `code`
  - `verifyCode` (string, required): 4.1 接口返回的 `verifyCode`
  - `onlyCheck` (boolean, optional): 默认为 `true`。
    - `true`: 仅检查是否绑定。
    - `false`: 如果已绑定，直接执行登录逻辑并返回 Token。
- **Response (onlyCheck=true)**:
  ```json
  {
    "code": 0,
    "msg": "验证成功",
    "data": {
      "allready_bind": true // true: 已绑定本地账号; false: 未绑定 (需调用 bind 或 register)
    }
  }
  ```
- **Response (onlyCheck=false, allready_bind=true)**:
  ```json
  {
    "code": 0,
    "msg": "success",
    "data": {
      "token": "...",       // 登录 Token
      "user": { ... }       // 用户信息
    }
  }
  ```
- **Response (onlyCheck=false, allready_bind=false)**:
  ```json
  {
    "code": -503,
    "msg": "该平台未绑定过该账号",
    "data": {
      "allready_bind": false
    }
  }
  ```

### 4.4 直接登录 (Direct Login)
- **URL**: `/api/third/login`
- **Method**: `GET`
- **Params**:
  - `platform` (string, required): 平台名称
  - `code` (string, required): 4.1 接口返回的 `code`
  - `verifyCode` (string, required): 4.1 接口返回的 `verifyCode`
- **Description**: 尝试直接使用第三方账号登录。如果未绑定，将返回错误。
- **Response (Success)**:
  ```json
  {
    "code": 0,
    "msg": "success",
    "data": {
      "token": "...",
      "user": { ... }
    }
  }
  ```
- **Response (Error)**:
  ```json
  {
    "code": -503,
    "msg": "该平台未绑定过该账号",
    "data": null
  }
  ```

### 4.5 绑定账号 (Bind Account)
- **URL**: `/api/third/bind`
- **Method**: `POST`
- **Headers**:
  - `Authorization`: Bearer Token (必须已登录)
  - `X-Action-Token`: (Required) 操作授权令牌，通过 `/api/user/action_token` (mfaType: "ThirdPartyBind") 获取
- **Params (Query)**:
  - `platform` (string, required): 平台名称
  - `code` (string, required): 4.1 接口返回的 `code`
  - `verifyCode` (string, required): 4.1 接口返回的 `verifyCode`
- **Description**: 将当前登录用户与第三方账号绑定。
- **Response**:
  ```json
  {
    "code": 0,
    "msg": "绑定成功",
    "data": null
  }
  ```
- **Error Codes**:
  - `-502`: 该平台已经绑定过账号

### 4.6 第三方注册 (Register via Third-Party)
- **URL**: `/api/third/register`
- **Method**: `POST`
- **Params (Query)**:
  - `platform` (string, required): 平台名称
  - `code` (string, required): 4.1 接口返回的 `code`
  - `verifyCode` (string, required): 4.1 接口返回的 `verifyCode`
- **Description**: 使用第三方账号信息创建一个新的本地用户，并自动登录。
- **Response**:
  ```json
  {
    "code": 0,
    "data": {
        "flashToken": "eyJhb...",
        "id": 37,
        "token": "eyJhb..."
    },
    "msg": "登录成功"
  }
  ```
- **Error Codes**:
  - `-502`: 该账号已经被绑定 (不能重复注册)

### 4.7 解绑账号 (Unbind Account)
- **URL**: `/api/third/unbind`
- **Method**: `POST`
- **Headers**:
  - `Authorization`: Bearer Token
  - `X-Action-Token`: (Required) 操作授权令牌，通过 `/api/user/action_token` (mfaType: "Unbind") 获取
- **Params (Query)**:
  - `platform` (string, required): 平台名称
- **Description**: 解除当前用户与指定第三方平台的绑定。
- **Response**:
  ```json
  {
    "code": 0,
    "msg": "解绑成功",
    "data": null
  }
  ```

---

## 5. GitLab 集成 (GitLab Integration) (未使用, 不测试)

> 注意：本模块返回格式为 `{ "success": true/false, "message": "..." }`

### 5.1 创建 GitLab 用户
- **URL**: `/api/gitlab/user/create`
- **Method**: `POST`
- **Body**:
  ```json
  {
    "userId": 123,       // (Required) 本地用户ID
    "password": "...",   // (Required) GitLab 密码
    "email": "..."       // (Optional)
  }
  ```

### 5.2 删除 GitLab 用户
- **URL**: `/api/gitlab/user/delete`
- **Method**: `POST`
- **Body**:
  ```json
  { "userId": 123 }
  ```

### 5.3 修改密码
- **URL**: `/api/gitlab/user/password`
- **Method**: `POST`
- **Body**:
  ```json
  { "userId": 123, "password": "new_password" }
  ```

### 5.4 创建 Impersonation Token
- **URL**: `/api/gitlab/user/token/create`
- **Method**: `POST`
- **Body**:
  ```json
  { "userId": 123 }
  ```
- **Response Success**: `{ "success": true, "token": "..." }`

### 5.5 删除 Impersonation Token
- **URL**: `/api/gitlab/user/token/delete`
- **Method**: `POST`
- **Body**:
  ```json
  { "userId": 123 }
  ```

### 5.6 邀请加入项目
- **URL**: `/api/gitlab/project/invite`
- **Method**: `POST`
- **Body**:
  ```json
  {
    "userId": 123,       // (Required)
    "projectId": 456,    // (Required)
    "accessLevel": 30    // (Required) 访问级别
  }
  ```
- **Access Levels**:
  - `0`: NoAccess
  - `5`: MinimalAccess
  - `10`: Guest
  - `20`: Reporter
  - `30`: Developer
  - `40`: Maintainer

### 5.7 查询注册 GitLab 同步补偿任务列表
- **URL**: `/api/gitlab/sync/tasks`
- **Method**: `GET`
- **Auth**: 需要 `Authorization: Bearer <token>` 且为厂商超级管理员 (`SuperAdminFilter`)
- **Query Params**:
  - `status` (string, optional): 过滤状态（`pending` / `succeeded` / `abandoned` / `all`），默认全部
  - `limit` (int, optional): 返回条数，默认 50，最大 200
  - `offset` (int, optional): 偏移量，默认 0
- **Response**:
  ```json
  {
    "code": 0,
    "msg": "查询成功",
    "data": {
      "tasks": [
        {
          "id": 1,
          "userId": 1001,
          "username": "user1",
          "email": "user1@example.com",
          "projectId": 1,
          "accessLevel": 30,
          "gitlabUserId": null,
          "failedStep": "create_user",
          "status": "pending",
          "retryCount": 0,
          "lastError": "GitLab服务不可用...",
          "lastAttemptAt": "2026-12-01 09:30:00",
          "createdAt": "2026-12-01 09:30:00",
          "updatedAt": "2026-12-01 09:30:00"
        }
      ],
      "total": 1,
      "limit": 50,
      "offset": 0
    }
  }
  ```

### 5.8 手动触发 GitLab 同步补偿恢复
- **URL**: `/api/gitlab/sync/recover`
- **Method**: `POST`
- **Auth**: 需要 `Authorization: Bearer <token>` 且为厂商超级管理员 (`SuperAdminFilter`)
- **Body** (可选 JSON，全部字段均可选):
  ```json
  {
    "taskId": 1,
    "userId": 1001,
    "limit": 50
  }
  ```
- **Response**:
  ```json
  {
    "code": 0,
    "msg": "补偿恢复执行完成",
    "data": {
      "processed": 1,
      "succeeded": 1,
      "failed": 0,
      "abandoned": 0,
      "skipped": false,
      "results": [
        {
          "taskId": 1,
          "userId": 1001,
          "status": "succeeded",
          "failedStep": "done",
          "gitlabUserId": 123
        }
      ]
    }
  }
  ```

---

## 6. 系统接口 (System)

### 6.1 Ping
- **URL**: `/api/system/ping`
- **Method**: `GET`
- **Response**:
  ```json
  {
    "code": 0,
    "msg": "pong",
    "data": {
      "serverTime": 1714348800
    }
  }
  ```

---

## 7. OAuth2 端点 (OAuth2 Endpoints)

> 本节接口符合标准 OAuth2 规范，用于 Token 验证、吊销及公钥分发。

### 7.1 JWKS 公钥端点
- **URL**: `/.well-known/jwks.json`
- **Method**: `GET`
- **Description**: 返回 RSA 公钥的 JWKS (JSON Web Key Set) 格式，用于 OAuth2 客户端验证 Token 签名。建议客户端缓存此响应，缓存时长由 `Cache-Control` 头指定。
- **Response**:
  ```json
  {
    "keys": [
      {
        "kty": "RSA",
        "alg": "RS256",
        "use": "sig",
        "kid": "ueadmin-rsa-1",
        "n": "...",
        "e": "..."
      }
    ]
  }
  ```

### 7.2 Token 内省端点 (Introspection)
- **URL**: `/api/oauth2/introspect`
- **Method**: `POST`
- **Description**: 验证 Token 的有效性并返回详细信息。接受 `token` 参数（POST body 或 form 格式）。
- **Params**:
  - `token` (string, required): 要验证的 AuthToken 或 FlashToken
- **Response (active=true)**:
  ```json
  {
    "active": true,
    "sub": "33",
    "user_id": 33,
    "token_type": "Bearer",
    "username": "TestAccount",
    "nickname": "TestAccount",
    "email": "test@qq.com",
    "roles": ["user"],
    "exp": 1714348800
  }
  ```
- **Response (active=false)**:
  ```json
  {
    "active": false
  }
  ```

### 7.3 Token 吊销端点 (Revocation)
- **URL**: `/api/oauth2/revoke`
- **Method**: `POST`
- **Description**: 吊销指定的 Token，使其立即失效。接受 `token` 参数（POST body 或 form 格式）。
- **Params**:
  - `token` (string, required): 要吊销的 Token
- **Response**:
  ```json
  {
    "result": "ok"
  }
  ```

> **RFC 8628 变更（重要）**：下面 7.4–7.7 的 `state` 流程已废弃，`state` 不再能换 token。
> 新契约是 `device_code` + `user_code` + `POST /api/oauth2/token`，详见
> [UEADMIN-OAUTH2-RFC8628.md](UEADMIN-OAUTH2-RFC8628.md)。以下内容仅保留为历史参考。

### 7.4 设备登录发起 (Device Login Start，历史)
- **URL**: `/api/oauth2/login/start`
- **Method**: `POST`
- **Body**: `{ "redirect_uri": "http://127.0.0.1:45678/cb" }`
- **Description**: 发起 OAuth2 设备登录会话，用于 Pidgin 等客户端“浏览器登录 → 轮询取 token”。`redirect_uri` 仅允许 loopback 地址（host 严格为 `127.0.0.1` / `localhost` / `[::1]`，scheme 仅 `http`）；为空时兼容旧 `ueloginreturn://` 流程。
- **Response (Success)**:
  ```json
  {
    "code": 0,
    "msg": "success",
    "data": {
      "state": "ab12cd34...",
      "login_url": "/login?state=ab12cd34...&redirect_uri=http%3A%2F%2F127.0.0.1%3A45678%2Fcb",
      "expires": 600
    }
  }
  ```
- **错误码**:
  - `-703` `redirect_uri` 非法（非严格 loopback）
  - `-103` 服务未初始化

### 7.5 设备登录状态轮询 (Device Login Check)
- **URL**: `/api/oauth2/login/check?state={1}`
- **Method**: `GET`
- **Params**:
  - `state` (string, required): `login/start` 返回的一次性 state
- **Description**: 轮询设备登录结果。未登录完成返回 `active:false` 且不消费 state（可继续轮询）；登录完成后返回 `active:true` 并携带 `token`、`flashToken`、`username`，**取后即废**（第二次调用返回 `-702`）。
- **Response (未完成)**:
  ```json
  { "code": 0, "msg": "success", "data": { "active": false } }
  ```
- **Response (已完成)**:
  ```json
  {
    "code": 0,
    "msg": "success",
    "data": {
      "active": true,
      "token": "...",
      "flashToken": "...",
      "username": "roasal"
    }
  }
  ```
- **错误码**:
  - `-701` state 不存在、已过期或已消费
  - `-702` state 已被其他请求消费（含并发轮询抢占）
  - `-302` 用户不存在（用户已删除）
  - `-103` 查询用户失败
  - `-308` 更新失败

### 7.6 设备登录页 (Device Login Page)
- **URL**: `/login?state={1}&redirect_uri={2}`
- **Method**: `GET`
- **Description**: 渲染设备登录 HTML 页面。提供两个 tab：
  - **账号密码**：原生表单 POST 到 `/login`（同源，避开 fetch 的 CORS 预检）。
  - **扫码登录**：首次切到该 tab 时调 `GET /api/third/authorization_url?platform=<qq|wechat>&ueadmin_state=<state>` 建一条第三方登录会话；微信用官方 `wxLogin.js` 在页内渲染二维码（`self_redirect=false`，扫码确认后整页跳到 `/api/third/wechat`），QQ 因无官方页内二维码组件改为跳转 QQ 登录页。二维码 2 分钟有效，页面提供「刷新二维码」。
  - 两个平台各自持有一条第三方登录记录、都指向同一个设备会话，谁先扫码完成都能让该会话登录。
- **Params**:
  - `state` (string, required): `login/start` 返回的 state
  - `redirect_uri` (string, optional): 登录成功后的 loopback 通知地址
- **Response**: HTML 页面。state 无效/过期返回 400。

### 7.7 设备登录页密码登录 (Device Login By Password)
- **URL**: `/login`
- **Method**: `POST`
- **Body**: 支持两种提交格式
  - JSON: `{ "state": "...", "userName": "...", "passWord": "...", "redirect_uri": "..." }`
  - 原生 HTML 表单: `application/x-www-form-urlencoded`（登录页使用原生表单导航，避免跨域预检）；字段名与 JSON 相同
- **Description**: 设备登录页的账号密码登录。登录成功把 `userId` 写入设备会话，并 302 跳转到创建会话时保存的 `redirect_uri`（loopback，仅通知）；请求体里的 `redirect_uri` 必须与会话保存值一致，否则拒绝。未传 `redirect_uri` 时跳转 `ueloginreturn://success?state=<state>` 兼容旧客户端。
- **Response**:
  - 成功: 302 重定向到通知地址
  - 失败（JSON 请求）: JSON 错误
  - 失败（表单提交）: 302 回登录页 `/login?state=...&redirect_uri=...&error=<错误信息>`，由登录页展示错误（原生表单导航无法读取 JSON 响应体）
- **错误码**:
  - `-101` 请求体非 JSON
  - `-102` 缺少参数
  - `-701` state 不存在或已过期
  - `-702` 该登录会话已完成，请直接使用 login/check 获取 token
  - `-703` redirect_uri 与登录会话不一致
  - `-301` 用户名或密码错误

### 7.8 设备登录完成页 (Device Login Done)
- **URL**: `/login/done`
- **Method**: `GET`
- **Description**: 登录完成提示页（✔ 登录成功 / 可以关闭此浏览器窗口）。客户端 loopback 收到通知后不再返回纯文本，而是 302 跳到这里展示结果。
- **Params**: 无。
- **Response**: HTML 页面。**不做任何状态校验** —— 客户端收到 loopback 通知后会立刻轮询 `login/check`，此时 state 可能已被一次性消费，所以这一页必须与会话解耦。


## 8. 账号中心 / 团队 / 授权（阶段 1）

> 登录后客户端只调 `bootstrap` 一个接口即可拿到余额、团队、付费期、角色与云端功能授权；
> 团队管理由团队管理员在客户端内完成；付费期与功能授权由厂商超管在后台设置。
> 厂商超管的判据有两条（满足其一即可）：`privilege` 的 `Admin` 位，或系统角色 `super_admin`（见 8.7–8.11）。
>
> 说明：`POST /api/team/member` 目前只要求登录（`AuthFilter`），未强制 ActionToken —— 团队管理员未必绑定 MFA。
> 后续接入时在路由上补 `ActionTokenMiddleware` 并在 `services/ActionTokenService.cpp` 登记同样路由。

### 8.1 账号中心聚合 (Bootstrap)
- **URL**: `/api/me/bootstrap`
- **Method**: `GET`
- **Header**: `Authorization: Bearer {token}`
- **Response**:
```json
{
  "code": 0, "msg": "success",
  "data": {
    "userId": 12, "privilege": 3, "isSuperAdmin": false,
    "mustChangePwd": false, "balanceCents": 0,
    "team": { "id": 5, "name": "Team-5-acme", "status": 1, "roleCode": "team_admin" },
    "subscription": {
      "startDate": "2026-10-26", "endDate": "2027-10-26", "active": true,
      "plan": "plus", "isTrial": false, "remainingDays": 365
    },
    "hasSubscriptionRecord": true,
    "products": {
      "pdms": { "active": true, "source": "subscription", "startDate": "2026-10-26",
                "endDate": "2027-10-26", "remainingDays": 365 },
      "ueaicad": { "active": true, "source": "subscription", "plan": "plus",
                   "startDate": "2026-10-26", "endDate": "2027-10-26",
                   "isTrial": false, "remainingDays": 365 }
    },
    "addons": { "credits": 500, "storageGb": 100 },
    "featureAuth": { "cloud_project": true, "online_update": false },
    "latestVersion": ""
  }
}
```
- `subscription` 固定为 **UEAICAD** 视图；`product='pdms'` 的记录不会混入，避免污染 AI 套餐与剩余天数。
- `products.pdms.source`：`subscription`（本产品有效记录）/ `vendor` / `legacy`（零记录存量）/ `none`。平台订阅不再隐含 AutoPDMS；`pdms.active` 只由 `product='pdms'` 的有效记录决定。
- `hasSubscriptionRecord`：是否存在 `status=1` 的订阅记录（含已到期），用于区分“真存量”与“AutoPDMS-only / 已到期”。
- 无团队时 `team` 字段缺失；无付费记录时 `startDate`/`endDate` 为空串、`active=false`、`plan=""`、`isTrial=false`、`remainingDays=0`；
  功能授权缺失视为关闭（账号级 `user_feature_auth` 覆盖团队级 `team_feature_auth`）。
- **厂商团队**（`team.is_vendor=true` 且团队启用）：所有有效成员享最高权益，与库里是否有订阅/授权记录无关：
  `vendorMax=true`，`subscription={startDate:"",endDate:"无限期",active:true,plan:"max",isTrial:false,remainingDays:0}`，
  `products.pdms` 与 `products.ueaicad` 均 `active=true, source="vendor", endDate="无限期"`（`ueaicad.plan="max"`），
  `featureAuth.cloud_project` 与 `featureAuth.online_update` 均为 `true`，`hasSubscriptionRecord` 仍反映实际记录是否存在。
- `isTrial=true` 表示注册赠送的试用期：注册会同时写入平台与 AutoPDMS 两条同起止日试用记录（`plan="trial"`）；`remainingDays` 按北京时间自然日计算，到期当天仍为正数。
- `addons`：当前有效加购；`credits` 为积分包当月额度（月末到期），`storageGb` 为云工程空间加购 GB（365 天有效）。
- 试用/付费到期后仍可登录，客户端按 `subscription.active=false` 降级为免费版，详见 `docs/试用与订阅.md`。
- `team.status`：1 正常 / 2 停用；团队停用时 `featureAuth` 一律为 `false`（在线更新检查返回 `reason=team_disabled`）。
- `isSuperAdmin`：`privilege` 的 `Admin` 位或系统角色 `super_admin` 任一成立即为 `true`。

### 8.2 我的团队 (Get Team)
- **URL**: `/api/team`
- **Method**: `GET`，`Authorization: Bearer {token}`
- **Response**: `data = { team{id,name,roleCode}, subscription{startDate,endDate,active,plan,isTrial,remainingDays}, hasSubscriptionRecord, products{pdms,ueaicad}, canGrantTeamAdmin, canGrantSuperAdmin, isVendor, members[] }`，
  `members[]` 元素：`userId, userName, nickName, roleCode, roleName, roles[]{code,name}, status(1 正常/2 停用), mustChangePwd, createdAt`
- `canGrantTeamAdmin`：当前账号能否授予团队管理员（厂商超管或团队所有者）。
- `canGrantSuperAdmin`：仅厂商团队（`team.is_vendor=true`，当前为优易公司）且当前账号是超管时为 true；
  其他团队恒为 false，客户端据此隐藏「超级管理员」选项。
- `roles` 是成员的全部角色；厂商团队会把系统角色 `super_admin` 一并返回，显示为「超级管理员」。
- 厂商团队（`team.is_vendor=true`）返回的 `vendorMax=true`，`subscription` 与两个产品均按无限期最高权益返回：`active=true`、`plan="max"`、`endDate="无限期"`，`products.pdms`/`products.ueaicad` 的 `source="vendor"`。
- **错误码**: `-802` 用户不属于任何团队

### 8.3 团队管理员新建成员 (Create Member)
- **URL**: `/api/team/member`
- **Method**: `POST`，`Authorization: Bearer {token}`
- **Body**:
```json
{
  "userName": "acme",
  "password": "initial-password",
  "roleCodes": ["engineer", "pm"],
  "systemRoleCodes": ["super_admin"],
  "nickName": "Acme"
}
```
- `roleCodes`：`scope=2` 的团队角色，至少一个；`team_admin` 仅厂商超管/团队所有者可授予。
- `systemRoleCodes`：可选，目前只支持 `super_admin`；**仅厂商团队 + 当前操作者是超管**可传。
  老客户端不传该字段时保持普通成员。
- **说明**: 仅团队管理员可调用；新账号 `must_change_pwd=true`（首次登录强制改密），并自动加入调用者所在团队、余额 0。
- **Response**: `data = { userId }`
- **错误码**: `-102` 参数缺失/密码过短/团队角色为空、`-303` 用户名已存在、`-802` 不在团队、
  `-803` 非团队管理员、`-805` 角色不允许、`-807` 非厂商团队或非超管配置超管、`-804` 创建失败、
  `-105` 团队席位已满（提示已用/上限，需升级或增购）

#### 8.3.1 修改成员角色 (Update Member Roles)
- **URL**: `/api/team/member/{userId}`
- **Method**: `PATCH`，`Authorization: Bearer {token}`
- **Body**: `{ "roleCodes": ["engineer","pm"], "systemRoleCodes": ["super_admin"] }`
- **说明**:
  - `roleCodes` 为替换式团队角色，至少一个；团队所有者必须保留 `team_admin`。
  - `systemRoleCodes` 显式出现时才会改系统角色：传 `["super_admin"]` 授予，传 `[]` 回收；
    不传该字段表示老客户端，系统角色保持不动。
  - 超级管理员授予/回收会同时更新 `user.privilege` 的 Admin 位与 `user_system_role`；
    **仅厂商团队（`team.is_vendor=true`）且当前操作者是超管**可以操作，其他团队返回 `-807`。
- **错误码**: `-102` 团队角色为空、`-803` 非团队管理员、`-805` 未知角色、`-807` 非厂商团队/非超管、
  `-818` 团队创建者不能被降级。

### 8.4 厂商后台：团队列表 (Admin List Teams)
- **URL**: `/api/admin/teams?paid=1&expired=1`
- **Method**: `GET`，需要 `Admin` 权限
- **Response**: `data = { teams[]{ id, name, status, createdAt, subscription{startDate,endDate,active,plan,isTrial,remainingDays}, pdmsActive, hasSubscriptionRecord, memberCount } }`
- `subscription` 为 UEAICAD 视图；`pdmsActive` 为有效的 AutoPDMS 授权（仅 `product='pdms'` 记录，不再由 UEAICAD 推导）；`paid/expired` 过滤仍按 UEAICAD。
- 厂商团队（`is_vendor=true`）无订阅记录也按有效权益展示：`subscription.plan="max"`、`active=true`、`endDate="无限期"`、`isTrial=false`、`remainingDays=0`，`pdmsActive=true`；`paid` 过滤包含厂商团队，`expired` 过滤不含厂商团队。
- **错误码**: `-807` 需要管理员权限（HTTP 403）

### 8.5 厂商后台：设置付费期 (Admin Set Subscription)
- **URL**: `/api/admin/teams/{teamId}/subscription`
- **Method**: `PUT`，需要 `Admin` 权限
- **Body**: `{ "startDate": "2026-10-26", "endDate": "2027-10-26", "plan": "plus", "product": "ueaicad", "includePdms": true }`
- **说明**: 追加一条正式订阅记录（`is_trial=false`，保留历史），当前生效记录按 `(team_id, product)` 取 `end_date` 最大且 `status=1` 的一条。
  - `product` 可选，默认 `ueaicad`（平台订阅，不含 AutoPDMS）；AutoPDMS-only 传 `pdms`（plan 建议 `network`，按团队一价、不限节点）。
  - `includePdms=true` 且 `product=ueaicad` 时，一次写入平台 + AutoPDMS 两条同起止日记录；默认 `false`。
  - 新注册用户的 30 天试用由注册流程自动写入平台与 AutoPDMS 两条记录（`is_trial=true`），不要用本接口补试用。
  - 响应回显 `teamId, product, startDate, endDate, isTrial, includePdms`。
- **错误码**: `-801` 团队不存在、`-806` 日期不合法（格式或 start > end）、`-820` 订阅产品不合法

### 8.6 厂商后台：设置云端功能授权 (Admin Set Feature Auth)
- **URL**: `/api/admin/teams/{teamId}/feature-auth`
- **Method**: `PUT`，需要 `Admin` 权限
- **Body**: `{ "featureCode": "cloud_project|online_update", "enabled": true }`
- **说明**: 按 `(team_id, feature_code)` upsert；客户端 bootstrap 读取时账号级配置优先。
- **错误码**: `-801` 团队不存在、`-105` 未知功能代码

### 8.7 厂商后台：团队详情 (Admin Get Team)
- **URL**: `/api/admin/teams/{teamId}`
- **Method**: `GET`，需要 `Admin` 权限（`Admin` 位或系统角色 `super_admin`）
- **Response**:
```json
{
  "code": 0, "msg": "success",
  "data": {
    "team": {
      "id": 5, "name": "Team-5-acme", "status": 1,
      "ownerUserId": 12, "ownerName": "acme", "createdAt": "2026-10-26"
    },
    "subscription": {
      "startDate": "2026-10-26", "endDate": "2027-10-26", "active": true,
      "plan": "plus", "isTrial": false, "remainingDays": 365
    },
    "featureAuth": { "cloud_project": true, "online_update": true },
    "members": [
      { "userId": 12, "userName": "acme", "nickName": "acme", "roleCode": "team_admin",
        "roleName": "团队管理员", "status": 1, "mustChangePwd": false,
        "createdAt": "2026-10-26 10:00:00" }
    ],
    "memberCount": 1
  }
}
```
- 与 8.2 的区别：可指定任意团队，且额外返回创建者与团队状态。
- `team.isVendor=true` 时，`subscription` 与 `products` 按厂商团队有效权益返回（旗舰版 `max`、无限期、`ueaicad.source="vendor"`），不因缺少订阅记录显示为空。
- **错误码**: `-801` 团队不存在

### 8.8 厂商后台：团队改名 / 启停 (Admin Update Team)
- **URL**: `/api/admin/teams/{teamId}`
- **Method**: `PATCH`，需要 `Admin` 权限
- **Body**: `{ "name": "新团队名", "status": 1 }`（两个字段都可选，至少给一个；`status` 只能是 1/2）
- **说明**: 团队名全局唯一；停用后该团队的云端授权、在线更新检查与团队建号都会被拒绝。
- **错误码**: `-801` 团队不存在、`-815` 团队名已存在、`-105` 状态不合法、`-102` 未提供任何字段

### 8.9 厂商后台：修改成员角色 / 状态 (Admin Update Member)
- **URL**: `/api/admin/teams/{teamId}/members/{userId}`
- **Method**: `PATCH`，需要 `Admin` 权限
- **Body**: `{ "roleCode": "engineer|pm|team_admin|...", "status": 1 }`（两个字段都可选，至少给一个）
- **说明**:
  - `roleCode` 只接受团队角色（`role.scope = 2`），系统角色不能挂到团队成员位；
  - 团队创建者（`team.owner_user_id`）不允许被停用或降级为 `team_admin` 之外的角色，
    以保证团队始终有可管理的管理员（需换人时先转移团队所有权）。
- **Response**: `data = { member{...同 8.2 members 元素} }`
- **错误码**: `-801` 团队不存在、`-802` 账号不在该团队、`-805` 角色不存在或不可分配、
  `-818` 团队创建者不能被停用或降级、`-105` 状态不合法

### 8.10 厂商后台：账号检索 (Admin List Users)
- **URL**: `/api/admin/users?keyword={用户名或昵称}&limit=50`
- **Method**: `GET`，需要 `Admin` 权限
- **Response**:
```json
{
  "code": 0, "msg": "success",
  "data": { "users": [
    { "userId": 12, "userName": "acme", "nickName": "acme", "status": 1,
      "teamId": 5, "teamName": "Team-5-acme", "roleCode": "team_admin", "isSuperAdmin": false }
  ] }
}
```
- `keyword` 为空返回前 `limit` 个账号（`limit` 上限 200）。

### 8.11 厂商后台：授予 / 回收系统角色 (Admin Set System Role)
- **URL**: `/api/admin/users/{userId}/system-roles`
- **Method**: `POST`，调用者必须持有 **`Admin` 位**（仅有 `super_admin` 角色不够）
- **Body**: `{ "roleCode": "super_admin", "enabled": true }`
- **说明**: `super_admin` 是 `role.scope = 1` 的系统角色，经 `user_system_role` 直接挂到账号上，
  不占用团队里的唯一角色位；授予后该账号可调用 8.4–8.10 的全部接口。
  授予权只认 `Admin` 位，避免拿到角色的账号自行扩散；回填逻辑在迁移 `0003_super_admin.sql`。
- **Response**: `data = { userId, roleCode, enabled }`
- **错误码**: `-807` 调用者没有 `Admin` 位、`-101` 账号不存在、`-805` 角色不存在（目前只接受 `super_admin`）、
  `-102` 缺少 roleCode / enabled


### 8.12 团队管理员改团队名 (Rename Team)
- **URL**: `/api/team`
- **Method**: `PATCH`，`Authorization: Bearer {token}`
- **Body**: `{ "name": "新团队名" }`（去首尾空格，1~64 字符，全局唯一）
- **说明**: 只允许改**自己所在团队**，且调用者必须是该团队的 `team_admin`；厂商管理员也不能改其他团队名。
  个人团队（`team.is_personal=true`）改名后仍按标记识别，不影响「移除成员后回到个人团队」。
- **Response**: `data = { teamId, name }`
- **错误码**: `-102` 名称为空/超长、`-802` 不在团队、`-803` 非团队管理员、`-815` 名称已存在

### 8.13 移除团队成员 (Remove Member)
- **URL**: `/api/team/member/{userId}`
- **Method**: `DELETE`，`Authorization: Bearer {token}`
- **说明**: 只允许本团队 `team_admin`；成员不会被删号，而是移回其个人团队
  （`team.is_personal=true`，不存在则创建，角色重置为 `team_admin`）。
  团队创建者、调用者自己、团队最后一个有效管理员不能移除；目标是 `super_admin` 时仅超管可操作。
- **Response**: `data = { userId, teamId, teamName }`（`teamId/teamName` 为落回的个人团队）
- **错误码**: `-105` 个人团队/移除自己、`-802` 非本团队成员、`-803` 非团队管理员或最后一个管理员、
  `-807` 非超管移除超管、`-818` 团队创建者不能移除

### 8.14 厂商团队管理员：跨团队管理 (Vendor)
> 前缀 `/api/vendor`，只挂 `AuthFilter`；**服务层**校验调用者是「厂商团队的 `team_admin`」或超级管理员
> （`privilege` 的 `Admin` 位 / 系统角色 `super_admin`，与 `AdminFilter` 口径一致）。
> 非厂商团队的普通 `team_admin` 调用一律返回 `-807`。
> 只有厂商团队可以授予/回收 `super_admin`；授予 `team_admin` 仍要求调用者是超管或目标团队创建者。

| 接口 | 说明 |
|---|---|
| `GET /api/vendor/teams` | `data = { ownTeamId, teams[]{ id, name, status, isVendor, isPersonal, ownerUserId, memberCount, createdAt } }`，厂商团队排最前 |
| `GET /api/vendor/teams/{teamId}` | 与 8.7 相同的团队详情（`team{...,isVendor,isPersonal}` + `subscription` + `members[]`） |
| `POST /api/vendor/teams/{teamId}/members` | 在指定团队建号，Body 同 8.3（`userName/password/roleCodes/systemRoleCodes?/nickName?`） |
| `PATCH /api/vendor/teams/{teamId}/members/{userId}` | 修改指定团队成员角色，Body 同 8.3.1 |
| `DELETE /api/vendor/teams/{teamId}/members/{userId}` | 同 8.13 的保护规则，移回个人团队 |
| `POST /api/vendor/teams/{teamId}/members/move-in` | 跨团队移动：Body `{ "userIds": [1,2], "roleCodes": ["engineer"] }` |
| `GET /api/vendor/users?keyword=&excludeTeamId=&limit=` | 可移动用户检索：返回不在 `excludeTeamId` 的用户及其当前团队/角色 |

- **移动规则**：目标团队必须正常且不是个人团队；被移动者不能是当前团队的创建者（个人团队除外）；
  目标是 `super_admin` 时仅超管可移动；移入后 `team_member.team_id` 直接改到目标团队，
  `team_member_role` 整体替换为 `roleCodes`（至少一个）。
- **移动响应**：`data = { moved, failed, results[]{ userId, userName, ok, message } }`，逐行返回结果，单人失败不影响其他人。
- **注意**：移入/移除会改变该用户实际生效的团队订阅与功能授权（`team_subscription` / `team_feature_auth`），
  客户端在操作前应提示。
- **错误码**: `-102` 未选用户/角色为空、`-105` 个人团队或团队已停用、`-801` 团队不存在、
  `-803` 非厂商管理员或试图授予团队管理员、`-805` 未知角色、`-807` 非超管操作超管

## 9. 余额与支付

> 金额单位统一为 **分**（`bigint`），展示时除以 100。
> 支付宝电脑网站支付 / 订单码与微信 Native 已接入真实渠道；渠道未配置时下单返回 `-906`，不会退回模拟支付。
> 渠道 9 为模拟支付，仅 `TestMode` 下可用，生产环境一律拒绝。渠道回调先落 `payment_callback_log` 再入账，结算用幂等 CTE。
> 客户端默认使用 §9.9 的支付组接口。

### 9.1 创建充值订单
- **URL**: `/api/bill/order`
- **Method**: `POST`，`Authorization: Bearer {token}`
- **Body**: `{ "amountCents": 10000, "channel": 2, "idemKey": "可选，客户端生成的幂等键" }`
  - `channel`: 1 支付宝 / 2 微信 / 9 模拟（仅 TestMode）
  - `amountCents`: 1 ~ 10000000
- **Response**: `data = { orderNo, amountCents, channel, status(0 待支付), qrContent, qrPngBase64, payUrl, qrPngUrl, expireAt }`
  - 支付宝电脑网站支付返回 `payUrl`（收银台地址）；微信/订单码返回 `qrContent`（二维码串）
  - 同一 `idemKey` 重复下单返回原订单（不新建）；订单关闭/过期返回 `-902`
- **错误码**: `-903` 金额不合法、`-904` 渠道不支持、`-906` 渠道未配置或下单失败、`-104` 数据库错误

### 9.2 查询订单（轮询）
- **URL**: `/api/bill/order/{orderNo}`
- **Method**: `GET`，`Authorization: Bearer {token}`
- **Response**: `data = { orderNo, amountCents, channel, status, paid, createdAt, paidAt, qrContent, payUrl, qrPngUrl, balanceAfterCents?, refund? }`
  - 待支付时会向渠道主动查单（同一订单 4 秒最多一次）；`refund` 为最近一条退款申请
- **错误码**: `-901` 订单不存在或不属于当前用户

### 9.3 余额流水
- **URL**: `/api/bill/transactions?type=0&page=1&size=50`
- **Method**: `GET`，`Authorization: Bearer {token}`
- **Params**: `type`（0 全部 / 1 充值 / 2 消费 / 3 退款）、`page`、`size`（≤200）
- **Response**: `data = { total, page, size, items[]{ id, type, channel, amountCents, balanceAfterCents, remark, createdAt } }`
  - `channel`: 1 支付宝 / 2 微信 / 9 模拟 / 0 历史或非订单来源

### 9.4 模拟到账（仅模拟支付阶段）
- **URL**: `/api/bill/order/{orderNo}/mock-paid`
- **Method**: `POST`，`Authorization: Bearer {token}`
- **说明**: 需要 `TestMode.Enable=true`（生产一律禁用）；**幂等**，重复调用不会重复加余额。
  到账在同一条 SQL（CTE）内完成：订单置已支付 → 建余额行 → 加余额 → 记流水，并发安全。
- **Response**: `data = { orderNo, paid: true, amountCents, balanceAfterCents }`
- **错误码**: `-901` 订单不存在、`-902` 订单已关闭、`-905` 模拟支付未开启

### 9.4.1 加购下单（积分包 / 云工程空间）
- **URL**: `/api/bill/addon`
- **Method**: `POST`，`Authorization: Bearer {token}`；仅团队管理员
- **Body**: `{ "sku": "credits_500", "channel": 2, "idemKey": "客户端幂等键" }`
  - `sku`: `credits_500`（¥59 / 500 积分 / 当月有效）、`storage_100gb`（¥299 / 100GB / 365 天）、`storage_500gb`（¥1,299 / 500GB / 365 天）
  - `channel`: 1 支付宝 / 2 微信 Native（默认）/ 9 模拟（仅 TestMode）
- **Response**: `data = { orderNo, amountCents, productCode, productName, teamId, channel, status, qrContent, qrPngBase64, payUrl, qrPngUrl, expireAt }`
- **结算**: 支付成功后写入 `team_addon`（积分或 GB，带到期时间），**不加余额**；`order_no` 唯一，回调/查单幂等。
- **额度**: 积分包计入 AI 团队月度 token 额度（1 积分 = 100,000 tokens）；云空间计入 `quotaGb`。
- **退款**: 加购订单不支持退款（`-913`）。
- **错误码**: `-105` 未知 SKU 或非团队管理员、`-904` 渠道不支持、`-906` 渠道未配置/下单失败、`-104` 数据库错误

### 9.5 二维码
- **URL**: `/api/bill/qr/{orderNo}`
- **Method**: `GET`（无需登录）
- **Response**: `image/png`。按订单 `qr_content` 实时渲染；模拟订单/无二维码时返回占位图。
- 客户端通常直接用订单响应里的 `qrPngBase64`，无需再请求此接口。

### 9.6 用户申请退款
- **URL**: `/api/bill/order/{orderNo}/refund`
- **Method**: `POST`，`Authorization: Bearer {token}`
- **Body**: `{ "reason": "可选，≤200 字" }`
- **规则**: 仅订单本人；订单已支付且未超过 365 天；整单全额；当前余额 ≥ 订单金额；同一订单同时只能有一条有效申请。
- **错误码**: `-901` 订单不存在、`-913` 不符合退款条件/已有申请、`-911` 余额不足

### 9.7 我的已支付订单
- **URL**: `/api/bill/orders?page=1&size=20`
- **Method**: `GET`，`Authorization: Bearer {token}`
- **Response**: `data = { total, page, size, items[]{ orderNo, amountCents, channel, paidAt, refund? } }`

### 9.8 超管退款管理（仅超级管理员）
> 以下接口均需 `AuthFilter` + `SuperAdminFilter`；非超管返回 HTTP 403 / `-807`。

| 接口 | Method | 说明 |
| :--- | :--- | :--- |
| `/api/admin/refunds?status=-1&keyword=&page=1&size=50` | GET | 列表；status：-1 全部 / 0 待审核 / 1 退款中 / 2 已退款 / 3 已驳回 / 4 退款失败；keyword 匹配订单号/退款单号/用户名/邮箱 |
| `/api/admin/refunds/{id}` | GET | 详情 |
| `/api/admin/refunds/{id}/approve` | POST | 通过：扣减余额 → 调用渠道退款 → 已退款/退款中；失败自动冲正并返回 `-912` |
| `/api/admin/refunds/{id}/reject` | POST | 驳回（仅待审核/退款失败），body `{ "remark": "原因" }` |
| `/api/admin/refunds/{id}/sync` | POST | 查询渠道退款结果：成功→已退款；处理中→保持；失败→冲正余额 |
| `/api/admin/refunds/{id}/rollback` | POST | 仅退款中：手动回滚余额并标记失败（渠道卡单兜底） |


### 9.9 支付组（微信 + 支付宝双栏）

- **创建**：`POST /api/bill/order/group`，`Authorization: Bearer {token}`
  - Body：`{ "amountCents": 10000, "idemKey": "可选" }`
  - Response：`data = { groupNo, amountCents, paid, status, expireAt, balanceAfterCents, orders[], unavailable[] }`
    - `orders[]`：`{ orderNo, amountCents, channel, status, paid, qrContent, qrPngBase64, payUrl, qrPngUrl, expireAt, expired }`
    - `unavailable[]`：`{ channel, message }`，渠道未配置时不出单
  - 同一 `idemKey` 返回原支付组；组内每单 `idem_key` 带 `:1` / `:2` 后缀
- **轮询**：`GET /api/bill/order/group/{groupNo}`，`Authorization: Bearer {token}`
  - 待支付时会向各渠道主动查单（同一订单 4 秒最多一次）
  - `paid=true` 时返回 `balanceAfterCents`；`status`：0 待支付 / 1 已支付 / 2 已关闭或过期
- **行为**：任一方支付成功后关闭同组另一笔；若另一笔也已支付，为后结算的一笔自动生成待审核退款申请。
- **错误码**：`-903` 金额不合法、`-906` 渠道未配置或下单失败、`-901` 支付组不存在、`-104` 数据库错误

## 10. 厂商后台：角色 / 权限 / 权限组（RBAC）

> 前缀 `/api/admin`，均需 `AuthFilter` + `AdminFilter`（`privilege` 的 `Admin` 位或系统角色 `super_admin`），
> 非管理员返回 HTTP 403 / `-807`。
> `role.code` 与 `permission.code` 创建后**不可修改**（服务端鉴权与客户端映射依赖 code）；
> `permissionIds` 一旦出现在请求体里即为**整组替换**（传 `[]` 表示清空）。

### 10.1 角色
| 接口 | 说明 |
|---|---|
| `GET /api/admin/roles` | `data.roles[] = { id, code, name, scope(1 系统/2 团队), builtin, permissionIds[] }` |
| `POST /api/admin/roles` | Body `{ code, name, scope? }`；重复 code → `-815` |
| `PATCH /api/admin/roles/{id}` | Body `{ name?, permissionIds? }`，至少提供一个；不存在的权限 id → `-812` |
| `DELETE /api/admin/roles/{id}` | 内置角色（super_admin/team_admin/engineer/pm）或 `scope=1` 的系统角色 → `-816`；仍被 `team_member` 引用 → `-814` |

- `super_admin`（超级管理员）是预置的系统角色：`scope=1`、`builtin=true`、默认拥有全部已登记权限，
  通过 8.11 授予账号后即可跨团队查看/修改数据；它由 `0003_super_admin.sql` 种入，不随普通 RBAC CRUD 删除。

### 10.2 权限
| 接口 | 说明 |
|---|---|
| `GET /api/admin/permissions` | `data.permissions[] = { id, code, module, action }` |
| `POST /api/admin/permissions` | Body `{ code, module, action }`；重复 code → `-815` |
| `PATCH /api/admin/permissions/{id}` | Body `{ module?, action? }`，至少提供一个 |
| `DELETE /api/admin/permissions/{id}` | 仍被角色或权限组引用 → `-814` |

### 10.3 权限组
| 接口 | 说明 |
|---|---|
| `GET /api/admin/permission-groups` | `data.groups[] = { id, name, permissionIds[] }` |
| `POST /api/admin/permission-groups` | Body `{ name, permissionIds? }`；重名 → `-815` |
| `PATCH /api/admin/permission-groups/{id}` | Body `{ name?, permissionIds? }` |
| `DELETE /api/admin/permission-groups/{id}` | 同时清空组内 `group_permission` |


## 11. 在线更新（安装包分发）

> 客户端只有在 **已登录 + 团队已付费 + 已开通 online_update 授权** 时才能看到/下载安装包。
> **厂商团队**（`team.is_vendor=true`）的所有有效成员视为已付费且已开通 `online_update`（无限期），不要求库里有订阅/授权记录；团队停用仍返回 `reason=team_disabled`。
> 安装包存放在 `custom_config.Installer.StoreDir`（默认 `./installers`），由本服务直出下载（前面可再挂 nginx）。
> 上传接口需要 `multipart/form-data`，服务端已把请求体上限放宽到 2GB，超过 8MB 的部分落临时文件。

### 11.1 检查更新
- **URL**: `/api/update/check?currentVersion=11.7.120&platform=win32`
- **Method**: `GET`，`Authorization: Bearer {token}`
- **Response**（`hasUpdate=false` 时也返回 200）：
```json
{ "code": 0, "msg": "success", "data": {
    "hasUpdate": true, "reason": "ok",
    "currentVersion": "11.7.120", "latestVersion": "11.7.121",
    "version": "11.7.121", "buildNo": 202610271350,
    "fileName": "UEAP_PRJ_11.7.121_Setup.exe", "sizeBytes": 123456789,
    "sha256": "…", "notes": "…", "publishedAt": "2026-10-26 17:00:00",
    "downloadUrl": "https://im.uesoft.com/api/update/download/11.7.121",

    "packageKind": "delta",
    "deltaFromVersion": "11.7.120",
    "deltaFileName": "UEAP_PRJ_11.7.121_Delta_from_11.7.120_Win32.exe",
    "deltaSizeBytes": 5242880,
    "deltaSha256": "…",
    "deltaInstallBytes": 12345678,
    "deltaDownloadUrl": "https://im.uesoft.com/api/update/download/11.7.121?kind=delta&fromVersion=11.7.120",
    "deltaManifestUrl": "https://im.uesoft.com/api/update/delta/11.7.121/manifest?fromVersion=11.7.120"
} }
```
- `packageKind`：`full`（默认）/ `delta`。只有存在**基线精确等于** `currentVersion` 且已发布的差量时才为 `delta`；
  `downloadUrl` **始终是全量包**，老客户端不认识新字段仍走全量，行为不变。
- `deltaInstallBytes` 是差量解压后需落盘的总字节数（客户端预检磁盘空间用）。
- `reason` 取值：`ok` / `not_paid` / `expired`（曾付费但已过期）/ `no_auth`（未开通云端更新授权）/
  `no_package`（没有已发布安装包）/ `no_update`（已是最新）/ `below_min_version`（低于该包的最低版本要求）。
  除 `ok` 外一律 `hasUpdate=false`；`below_min_version` 时额外返回 `minVersion`。
- 版本比较按 `a.b.c` 数字逐段比较。
- **最低版本**：已发布包若配了 `minVersion`，客户端 `currentVersion` 低于它时不返回本更新，
  必须先升级到中间版本；留空表示不限。
- **旧编号兼容**：老安装写的是日期式版本（如 `11.7.20261020`，patch 为构建日期），新包改用递增序号
  （如 `11.7.122`）。当客户端 patch 是 8 位日期、而最新包 patch 是序号时，判定改为比较
  「客户端构建日期 vs 发包日期（published_at，缺失时取 buildNo 前 8 位）」，因此老安装能直接收到新包；
  升级一次后版本号统一为 `11.7.x`，后续按数字段正常比较。

### 11.2 下载安装包
- **URL**: `/api/update/download/{version}`（全量）
- **URL**: `/api/update/download/{version}?kind=delta&fromVersion=11.7.120`（差量，两个参数都必填）
- **Method**: `GET`，`Authorization: Bearer {token}`
- **Response**: 二进制流，`Content-Disposition: attachment; filename="…"`
- **错误码**: `-808` 团队未付费、`-809` 未开通更新授权、`-817` 安装包/差量不存在或未发布、
  `-102` 差量下载缺少 `fromVersion`

### 11.2.1 差量清单（客户端预检）
- **URL**: `GET /api/update/delta/{toVersion}/manifest?fromVersion=11.7.120`
- **Response**: `data` 即差量清单：`{ schemaVersion, fromVersion, toVersion, files[], deletes[], forceGroups[], baseFiles[], totalInstallBytes }`
- `baseFiles` 为不超过 20 个基线关键文件（path + sha256），客户端安装前抽查本地文件，不一致自动改拉全量。
- 权限与下载一致（登录 + 团队付费 + `online_update` 授权）。

### 11.3 厂商后台：安装包管理
| 接口 | 说明 |
|---|---|
| `POST /api/admin/installer/upload` | `multipart/form-data`：`version`(可空)、`buildNo`(可空)、`notes`、`minVersion`、`file`(必填, 仅 `.exe`)；落盘并计算 sha256，状态为**草稿(0)**；版本号重复 → `-815`。上传完成即触发差量自动生成（见 11.5） |
| `PATCH /api/admin/installer/{id}` | 编辑版本信息：Body `{ "version": "...", "buildNo": 0, "notes": "", "minVersion": "" }`（四项整体覆盖，`version` 必填）。只改库里的元数据，磁盘文件与 `file_path` 不动，下载仍按该记录取文件 |
| `POST /api/admin/installer/{id}/publish` | 发布：把该条置为已发布(1)，**其余已发布版本自动转为下线(2)**，保证同一时刻只有一个现行版本 |
| `POST /api/admin/installer/{id}/offline` | 下线：状态置为 2（记录保留，不再对外提供更新） |
| `DELETE /api/admin/installer/{id}` | 删除安装包：删库记录 + 磁盘文件/版本目录（不可恢复）。已发布(状态 1)时返回 `-8xx` 要求先下线；重复删除 → `-806` |
| `GET /api/admin/installer/list` | 列出全部安装包（含草稿/下线），字段：id/version/buildNo(64 位)/fileName/sizeBytes/sha256/notes/minVersion/status/createdAt/publishedAt |
- 状态：`0` 草稿 / `1` 已发布 / `2` 下线。
- `buildNo` 为 64 位整数；上传/编辑接口既接受 JSON number，也接受数字字符串。
- `version` 缺省时按文件名解析：`UEAP_PRJ_11.7.120_Setup.Win32.build-202610271350.exe`
  → `11.7.120`；`buildNo` 缺省时取 `build-` / `build_` 后的数字。`build_no` 已改为 `bigint`
  （迁移 `0006_installer_build_no_bigint.sql`），12 位时间戳无需截断，完整保存与返回。
  文件名不符合版本约定且未填 `version` → `-102`。
- 编辑时的错误码：`-102` 版本号为空或超长、`-105` 构建号为负、`-815` 版本号已存在、`-817` 安装包不存在。

### 11.4 分片上传（断点续传）

> 登录器新客户端使用本协议；旧的 `POST /api/admin/installer/upload`（multipart）保留兼容。
> 会话表 `installer_upload_session` 由迁移 `0007_installer_upload_session.sql` 创建；
> 临时文件在 `custom_config.Installer.UploadTempDir`（默认 `./uploads/installer-tmp`）。

**1）初始化会话**
- **URL**: `POST /api/admin/installer/upload/init`
- **Body**:
```json
{
  "version": "11.7.121",
  "buildNo": "202610271350",
  "notes": "",
  "minVersion": "11.7.120",
  "fileName": "UEAP_PRJ_11.7.121_Setup.Win32.build-202610271350.exe",
  "fileSize": 524288000,
  "fileSha256": "…64 hex…"
}
```
- **Response**: `data = { uploadId, offset, chunkSize, resumed, alreadyUploaded? }`
- 行为：
  - 同一 `version` 已存在且 sha256 相同 → `alreadyUploaded=true`，客户端直接当成功；
  - 同一管理员、同一 `fileSha256 + fileSize` 有未完成会话 → 返回原 `uploadId` 与已上传 `offset`；
  - 否则新建会话并返回 `offset=0`。
- 限制：单文件 ≤ 8GB；只接受 `.exe`；`fileSha256` 必须是 64 位十六进制。
- 错误：`-102` 参数缺失/版本超长、`-105` 大小/后缀/hash 不合法、`-815` 同版本已存在但 hash 不同。

**2）上传分片**
- **URL**: `POST /api/admin/installer/upload/{uploadId}/chunk?offset=N`
- **Body**: 原始二进制（`Content-Type: application/octet-stream`），单次 ≤ 8MB（客户端用 4MB）
- **Response**: `data = { offset }`，表示服务端当前已写入字节数。
- `offset` 必须等于服务端当前临时文件大小；不一致时不写入，直接返回真实 `offset` 让客户端重同步
  （用于“服务端已写入但响应丢失”的重试场景）。
- 错误：`-105` 会话不存在/已完成/分片越界、`-103` 写临时文件失败。

**3）完成**
- **URL**: `POST /api/admin/installer/upload/{uploadId}/complete`
- 校验临时文件大小与 sha256；一致后移动到 `Installer.StoreDir/<version>/<fileName>`，
  写入 `installer_version` 草稿（status=0），并将会话置为已完成（保留 7 天用于重复 complete 的幂等返回）。
- sha256 不一致 → 删除临时文件与会话，返回 `-105`，客户端需从 0 重传。
- 重复调用已完成会话 → 直接返回已有安装包信息。
- 错误：`-105` 未传完/校验失败/会话不存在、`-815` 同版本已被其它文件占用、`-103`/`-104` 落盘或数据库失败。

**清理**：每次 init 时清理 `updated_at` 超过 7 天的会话与临时文件（含已完成会话）。

> 注意：`main.cc` 的 `setClientMaxBodySize / setClientMaxMemoryBodySize` 必须在 `loadConfigFile` 之后设置；
> 否则配置默认的 1MB 上限会让分片/大请求在 90% 左右被断开（客户端表现为错误码 12031）。

### 11.5 差量包自动生成

> 不再需要人工上传差量包：全量包上传完成后，服务端在后台解包「上一版本」与「本版本」两个全量安装器，
> 逐文件 sha256 比对，生成清单驱动的 NSIS 差量安装器。全量包发布时差量自动生效。
> 依赖运行环境安装 `p7zip-full`（`7z`）与 `nsis`（`makensis`），资产在 `assets/delta/`。

| 接口 | 说明 |
|---|---|
| `GET /api/admin/update/delta/list` | 差量列表：id/fromVersion/toVersion/buildNo/fileName/sizeBytes/sha256/status/createdAt/publishedAt |
| `GET /api/admin/update/delta/jobs` | 最近 50 条生成任务：id/fromVersion/toVersion/status(0 排队/1 生成中/2 成功/3 失败/4 跳过)/message/createdAt/updatedAt |
| `GET /api/admin/update/delta/health` | 运行环境自检：`{ ok, autoEnabled, sevenZip{path,ok,version}, makensis{path,ok,version}, assetsDir, assetsOk, assetsMissing[], tempDir, tempFreeBytes, tempSpaceOk, forceGroups[] }`；`ok=false` 时按字段定位缺 7z/缺 makensis/缺资产/临时盘<10GB |
| `POST /api/admin/update/delta/rebuild` | Body `{ "fromVersion": "11.7.120", "toVersion": "11.7.121" }`，重新生成（会清掉该基线-目标已有的自动差量） |
| `POST /api/admin/update/delta/{id}/publish|offline` | 手工调整差量发布状态（自动流程通常不需要） |
| `DELETE /api/admin/update/delta/{id}` | 删除已下线的差量记录与磁盘文件 |

- 基线选择：优先最近一个**已发布**全量版本；没有已发布版本时取最近一个已上传且版本号更小的全量包。
- 强制整组替换目录（`project\UHS\UHS000`、`PHSPrjDB`、`AI\MCP\python`）有变化时，任务记为「已跳过」并提示只发全量包。
- 相关配置（`custom_config.Installer`）：`DeltaAuto`（默认 true）、`DeltaAssetsDir`（默认 `./assets/delta`）、
  `SevenZipPath`、`MakensisPath`、`DeltaTempDir`（留空用系统临时目录；需能放下两份约 4GB 安装树，
  也可用环境变量 `UEADMIN_DELTA_TEMP_DIR` 指定）。
- 迁移：`0016_update_delta.sql`（差量表）、`0017_delta_auto_build.sql`（任务表 + origin）。

## 12. 用户意见反馈

> 登录器「我的 → 意见反馈」使用。提交需要登录态；管理接口额外要求厂商超管（`AuthFilter + AdminFilter`）。
> 截图与日志附件都存放在 `custom_config.Feedback.StoreDir`（默认 `./uploads/feedback`）。
> 一条反馈最多 5 张截图，库里 `user_feedback_image(feedback_id, seq, image_name, image_mime)` 保存每张的文件名；
> 日志附件最多 8 个，库里 `user_feedback_attachment(feedback_id, seq, file_name, file_mime, file_size, stored_name)`。
> 建表迁移：`0005_user_feedback.sql` + `0008_feedback_multi_image.sql` + `0020_feedback_attachment.sql`（旧单图会回填为 `seq=0`）。

### 12.1 提交反馈
- **URL**: `/api/feedback`
- **Method**: `POST`，`Authorization: Bearer {token}`
- **Body**:
```json
{
  "category": 1,
  "content": "问题描述",
  "contact": "a@b.com",
  "appVersion": "11.7.120",
  "osInfo": "Windows 10/11 (x64)",
  "images": [
    { "mime": "image/png", "base64": "iVBORw0KGgo..." },
    { "mime": "image/jpeg", "base64": "/9j/4AAQSkZJRg..." }
  ],
  "attachments": [
    { "name": "APPDMSLogin10_20261120_101500_123.log", "mime": "text/plain", "base64": "..." },
    { "name": "ACAD_20261120_101500_123.dmp", "mime": "application/octet-stream", "base64": "..." }
  ]
}
```
- `category`：`0` 功能建议 / `1` 问题报错 / `2` 其他（缺省 0，越界按 2 处理）。
- `content` 必填（去空白后非空、≤ 20000 字节）；`contact` ≤ 200 字节；`appVersion/osInfo` ≤ 200 字节。
- `images` 可空，最多 5 张；每张只接受 `image/png` / `image/jpeg` / `image/bmp`，单张 ≤ 12MB、
  合计 ≤ 24MB，并校验文件头（PNG/JPEG/BMP）与格式一致。
- `attachments` 可空（客户端自动附带崩溃报告与运行日志）：最多 8 个，只接受 `.log` / `.txt` / `.dmp`，
  单文件 ≤ 12MB、合计 ≤ 20MB；`name` 会去路径/控制字符后作为展示名，落盘名由服务端生成。
  客户端通常附带 PDMS `CrashHandler` 在 `crash` 目录的最近一次 `.dmp + 同名 .log`，以及
  `ue_startup.log`、`phs_engine_stderr.log`、`phs_dao_errors.log`、`persist_diag.log` 的尾部与 `feedback-logs.txt` 清单。
- 兼容旧客户端：没有 `images` 数组时仍可传单张 `imageMime + imageBase64`；没有 `attachments` 字段按无附件处理。
- **Response**: `data = { feedbackId, categoryName, imageCount, attachmentCount }`
- **错误码**：`-102` 内容为空 / `-105` 截图数量、格式或大小不合法 / `-104` 数据库或落盘失败。

### 12.2 反馈列表（厂商）
- **URL**: `/api/admin/feedback/list?status=-1&page=1&size=50`
- `status`：`-1` 全部（默认）/ `0` 待处理 / `1` 已处理；`size` 取值 1~200。
- **Response**: `data = { total, page, size, items[] }`，按 `id` 倒序。
- `items[]` 字段：`id/userId/userName/category/categoryName/content/contact/appVersion/osInfo/hasImage/imageCount/imageMime/attachmentCount/attachmentNames/status/createdAt/handledAt`。
- `imageCount` 为该反馈的截图张数（0~5）；`imageMime` 是第一张的 MIME。
- `attachmentCount` 为日志附件个数（0~8）；`attachmentNames` 是原始文件名的 `、` 拼接串，供列表/导出展示。
- `userName` 是提交时的快照，用户改名/注销后仍能看出提交人。

### 12.3 读取截图（厂商）
- **URL**: `/api/admin/feedback/{id}/image?index=N`
- `index` 从 0 开始，取值 0~4；缺省为 0。
- **Response**: `data = { mime, base64, index }`
- **错误码**：`-105` 该反馈没有截图或序号不合法 / `-819` 反馈不存在 / `-103` 截图文件缺失。

### 12.4 读取日志附件（厂商）
- **URL**: `/api/admin/feedback/{id}/attachment?index=N`
- `index` 从 0 开始，取值 0~7；缺省为 0。
- **Response**: `data = { name, mime, size, index, base64 }`
- **错误码**：`-105` 该反馈没有这个附件或序号不合法 / `-819` 反馈不存在 / `-103` 附件文件缺失。

### 12.5 标记已处理（厂商）
- **URL**: `/api/admin/feedback/{id}/handle`
- **Method**: `POST`
- 置 `status = 1`，同时记录 `handled_at = now()`、`handled_by = 当前管理员`。
- **错误码**：`-819` 反馈不存在。

> 登录器里的「导出 Markdown」在客户端本地完成（含截图下载到 `<文件名>_images/`），不新增服务端接口。

## 13. 客户端环境信息

> 登录器在登录成功后自动采集本机环境并上报，成功静默、失败不影响登录。
> 提交需要登录态；管理接口只允许厂商超级管理员（`AuthFilter + SuperAdminFilter`，团队管理员不放行）。
> 同一 `(user_id, deviceKey)` 重复上报只覆盖更新（保留 `first_seen`），`userName` 为上报时快照。
> `deviceKey` 是客户端本地计算的加盐 SHA256（MachineGuid），服务端不接收计算机名、Windows 账号、文件路径。
> 建表迁移：`0014_client_env_report.sql`。

### 13.1 上报环境信息
- **URL**: `/api/client/env`
- **Method**: `POST`，`Authorization: Bearer {token}`
- **Body**（字段均可缺省，服务端只强校验 `deviceKey`）:
```json
{
  "schemaVersion": 1,
  "deviceKey": "3f9c2a71...（16-64 位十六进制）",
  "productVersion": "11.7.125",
  "cad":     { "product": "AutoCAD 2024", "version": "24.3s", "bits": "64", "lang": "简体中文" },
  "os":      { "name": "Windows 11 企业版", "version": "24H2", "build": "26100.2314",
               "arch": "x64", "lang": "中文（简体，中国）", "timezone": "UTC+08:00" },
  "cpu":     { "name": "Intel Core i7-12700", "cores": 12, "logical": 20 },
  "memory":  { "totalMb": 32768, "availMb": 18300 },
  "disk":    { "installFreeGb": 168 },
  "gpu":     { "name": "NVIDIA RTX A2000", "driver": "553.62" },
  "screen":  { "width": 2560, "height": 1440, "dpi": 120, "scale": "125%" },
  "boot":    { "loginMs": 1200, "cadMs": 4800, "dbMs": 2100 },
  "machine": { "admin": true, "dirWritable": true, "vm": false },
  "deps":    { "vcRuntime": "14.38", "dotnet": "4.8", "jetAce": true, "wps": "12.1", "office": "" },
  "modules": { "count": 12, "names": ["APPipeCommand.arx", "..."] }
}
```
- `deviceKey` 必填：16-64 位十六进制；`productVersion` 超长截断为 64 字节；整个请求体序列化后 ≤ 256KB。
- **Response**: `data = { ok: true }`
- **错误码**：`-102` deviceKey 缺失或不合法 / `-105` 环境信息过大 / `-302` 用户不存在 / `-104` 数据库错误。

### 13.2 环境上报列表（厂商，仅超级管理员）
- **URL**: `/api/admin/client/env/list?keyword=&page=1&size=50`
- `keyword` 为空表示全部，匹配用户名与客户端版本（服务端 LIKE）；`size` 取值 1~200。
- **Response**: `data = { total, page, size, items[] }`，按 `lastSeen` 倒序。
- `items[]` 字段：`id/userId/userName/deviceKey/productVersion/cadProduct/cadVersion/osName/cpuName/memoryMb/firstSeen/lastSeen/payload`。
- `firstSeen/lastSeen` 为东八区格式化字符串；`payload` 是上报时的完整环境 JSON 文本，客户端详情面板与 Markdown 导出都从这里取字段。
- **错误码**：`-807` 非厂商超管。
- 登录器里的「导出 Markdown」在客户端本地完成，不新增服务端接口。

## 14. 内置 AI 模型代理（阶段 1）

客户端（UE AI CAD 工作台本地桥）在登录后调用本接口；模型 Key 只保存在服务端配置，客户端不接触 Key。
工具循环在客户端桥执行：客户端把 `messages` 与 `tools` 发来，服务端只负责转发给 OpenAI 兼容模型并把结果原样返回。

**接口**: `POST /api/ai/chat`（需要 `Authorization: Bearer <token>`）

**配置**（`config.yaml` 的 `custom_config.AI`）：

| 字段 | 说明 |
| --- | --- |
| `Enabled` | 总开关，false 或 Key 为空时返回 -907 |
| `BaseUrl` | OpenAI 兼容地址（含版本前缀）。腾讯云 Token Plan 用 `https://tokenhub.tencentmaas.com/plan/v3`；TokenHub 按量付费用 `https://tokenhub.tencentmaas.com/v1` |
| `ApiKey` | 服务端模型 Key；Token Plan 的 Key 形如 `sk-tp-...`，只放服务端 |
| `Model` | 固定模型名，客户端不能覆盖；填 TokenHub 模型广场的 model id，内置 Agent 需支持 Function Calling（如 `hy4-flash` / `deepseek-v4-flash`） |
| `TimeoutSec` | 单次调用超时（秒），默认 180 |
| `MaxTokens` | 输出 token 上限，0 表示不限制 |
| `Secret` | 上游/企业自带 Key 落库加密密钥；至少 16 字符，生产建议 32 字节随机值（Base64 或 64 位十六进制）；也可用 `UE_AI_SECRET` 覆盖 |
| `ModelMultipliers` | 模型 ID → 积分消耗倍率；未配置时默认 1.0（1 积分 = 10 万 tokens）；模板默认：hy4-flash 1.0、deepseek-v4-flash 2.0、hy4-pro 9.0、deepseek-v4-pro 10.0 |
| `DefaultModelMultiplier` | 未配置模型时的默认倍率，默认 1.0 |

服务端会自动在 `BaseUrl` 后拼接 `/chat/completions`，并按 `Authorization: Bearer <Key>` 调用。以上字段均可用环境变量覆盖，生产环境可只注入 Key 而不落配置文件：`UE_AI_ENABLED` / `UE_AI_BASE_URL` / `UE_AI_KEY` / `UE_AI_MODEL` / `UE_AI_TIMEOUT_SEC` / `UE_AI_MAX_TOKENS`。

**腾讯云 Token Plan 接入**：购买套餐 → 在 TokenHub 控制台生成 `sk-tp-` Key → 填入 `BaseUrl=https://tokenhub.tencentmaas.com/plan/v3`、`ApiKey`、套餐内模型 id。配置后可运行 `python tools/ai_smoke.py --tools` 做一次最小联调，确认地址/Key/模型/Function Calling 均可用；自检不经过账号与数据库。厂商套餐额度不足或限流时，`/api/ai/chat` 返回 `-908` 并透传渠道错误信息；本系统的团队月度额度用尽返回 `-914`。

**腾讯云 TokenHub 按量付费接入**：在控制台开通按量付费 → 创建 API Key（与套餐 Key `sk-tp-` 不同）→ 上游类型选 `payg`，`BaseUrl=https://tokenhub.tencentmaas.com/v1`。按量按 token 后付费、每小时结算，`monthly_budget` 留 0 表示不限额。

**自动读取上游模型 ID**：管理端「AI 服务 → 上游与 Key → 添加上游」里点「读取模型列表」，服务端会按 `BaseUrl` 拼出兄弟端点 `GET <BaseUrl>/models` 拉取 model id，前端以候选下拉展示，选中即填入「承载模型」；也保留手填。承载模型留空表示该上游承接全部开放模型。实现要点：

| 情况 | 行为 |
|---|---|
| 上游返回 OpenAI 兼容 `{data:[{id}]}` / 裸数组 / `{models:[...]}` | 返回 `items[{id, ownedBy, displayName}]` |
| HTTP 401 / 403 | `-908`，提示 Key 无效或无权限 |
| HTTP 404 / 405 / 501 | `-908`，提示该上游不开放 `/models`，请按控制台手填 |
| 返回成功但列表为空 | `-908`，提示在控制台确认该 Key 可访问的模型 |
| 缺 `baseUrl` / `apiKey` | `-102`（缺少必要参数） |

接口：`POST /api/admin/ai/upstreams/models`（`AuthFilter` + `VendorConsoleFilter`）。请求体 `{baseUrl, apiKey}` 可直接测试未保存的配置；或给 `{id}` 复用库里已存的地址与 Key（Key 在服务端解密，不下发客户端）。

**请求**：

```json
{
  "messages": [{"role": "user", "content": "读取当前卷册"}],
  "tools": [{"type": "function", "function": {"name": "...", "parameters": {}}}],
  "tool_choice": "auto",
  "temperature": 0.2
}
```

**响应**：`data` 为模型原生的 OpenAI 响应（含 `choices[0].message.tool_calls`）。
平台订阅过期或仅开通 AutoPDMS 返回 -808；额度用尽返回 -914（`data.quota` 带 `plan/trial/monthlyTokens/usedTokens/remainingTokens`）；模型服务不可用返回 -908；未配置返回 -907。
额度按团队自然月汇总 `ai_usage_log.total_tokens`，并按模型倍率加权（`AI.ModelMultipliers`）；套餐额度在 `custom_config.Subscription.TokenQuota` 配置（free/trial/plus/pro/max，默认 10,000,000/50,000,000/500,000,000/1,250,000,000/3,000,000,000 tokens；1 积分 = 100,000 tokens，各模型消耗倍率见 `AI.ModelMultipliers`）。

**用量记账**（迁移 `0023_ai_usage.sql`）：

每次成功调用且上游返回 `usage` 时，服务端按一行写入 `ai_usage_log`：
`user_id`、`team_id`（记账时用户所在团队，无团队为 NULL）、`model`、`prompt_tokens`、
`completion_tokens`、`total_tokens`、`cache_hit_tokens`、`cache_miss_tokens`、`created_at`。
缓存命中优先取 DeepSeek 的 `prompt_cache_hit_tokens` / `prompt_cache_miss_tokens`，
其它 OpenAI 兼容厂商用 `prompt_tokens_details.cached_tokens` 折算未命中。
记账失败只写服务端日志，不影响模型响应。

**用量查询**: `GET /api/ai/usage?month=YYYY-MM`（需要 `Authorization`；`month` 省略取东八区当月）

- 所有成员返回 `self`：本人当月请求数与 token 汇总；
- 团队管理员 / 超级管理员额外返回 `team`（团队汇总）与 `members`（按席位明细，含 `userId` / `name` / `nickName`）；
- 返回字段：`month`、`teamId`（无团队为 `null`）、`self`、`team`、`members`；
- 查询当月时额外返回 `quota`：`plan`、`trial`、`monthlyTokens`、`usedTokens`、`remainingTokens`（团队月度积分池）；
- `month` 格式不合法返回 -102，数据库异常返回 -104。

### AI 服务管理（迁移 0028 / 0032 / 0033，厂商管理员）

厂商管理「AI 服务」页使用的管理接口，均需 `Authorization` + 厂商团队管理员/超级管理员：

- `GET /api/admin/ai/overview`：本月平台用量/成本、并发占用、上游列表、模型与并发设置；`settings` 附带 `priceTable`（官方价目表，上游 model id → 综合单价 元/百万 tokens）与 `basePricePerMillion`，供管理页「从上游目录添加模型」预填单价；
- `GET|POST /api/admin/ai/settings`：开放模型清单（含上游综合单价与折算倍率）、`defaultModel`、全局/团队并发、TPM、排队秒数、告警阈值。**模型不再分档**，`tiers` 已下线；响应同样附带 `priceTable` 与 `basePricePerMillion`（价目表不写入 `ai_setting.data`，落库单价仍以清单里管理员填的为准）；
- `GET|POST /api/admin/ai/upstreams`、`POST /api/admin/ai/upstreams/delete`：平台上游 Key（订阅套餐/按量计费）+ 承载模型清单；`apiKey` 只写不读，列表只返回 `keyHint`；
- `GET /api/admin/ai/teams`：有订阅/用量的团队、套餐、本月积分、AI 来源（平台池/自带 Key）。厂商团队没有订阅记录，但按实际权益返回 `plan="max"`（旗舰版）、`trial=false`、`endDate="无限期"`、`monthlyTokens/monthlyCredits=0`（不限额度）、`status="ok"`，不参与月度额度闸门；
- `POST /api/admin/ai/teams/byok`、`POST /api/admin/ai/teams/byok/remove`：企业自带 Key 绑定/解绑，可同时限定该 Key 承载的模型。

可选范围只看「开放模型清单」：厂商在设置页开放哪些模型，Studio 的模型菜单就列哪些，任何套餐都能选到全部开放模型，差别只在积分消耗（倍率 = 上游综合单价 ÷ 1.10 元/M）。

上游与企业 Key 由 `AI.Secret` / `UE_AI_SECRET` 派生 AES-256-GCM 密钥加密后落库；未配置密钥时保存返回 -105，聊天回退到 `AI` 配置。对话优先使用企业自带 Key；平台上游按 `priority` 依次尝试，额度/限流/网络失败自动切下一个。并发在进程内计数（全局 + 每团队），超出等待 `queueSeconds` 后返回 -106；TPM 按团队 60 秒滑窗近似统计。

## 15. 云工程（客户端直连存储）

文件本体由客户端凭预签名 URL 直传/直下，业务服务器只保存元数据、校验套餐配额并签发短期链接。
默认驱动为腾讯云 COS（`Driver=cos`），开发/私有部署可用 `Driver=local` 落盘到 `LocalStoreDir`。

**配置**（`config.yaml` 的 `custom_config.CloudProject`）：

| 字段 | 说明 |
| --- | --- |
| `Enabled` | 总开关；false 时 status 返回 `enabled=false`，其余接口 -105 |
| `Driver` | `cos` / `local` |
| `UrlExpireSec` | 预签名有效期（秒），最小 60 |
| `MaxFileSizeMb` | 单文件上限，默认 512 |
| `KeyPrefix` | 对象键前缀，默认 `cloud-projects` |
| `LocalStoreDir` / `LocalSecret` | local 驱动的落盘目录与签名密钥；密钥留空则进程内随机（重启后旧链接失效） |
| `Cos.SecretId` / `SecretKey` / `Bucket` / `Region` / `Endpoint` | COS 凭据；`Endpoint` 留空用 `{Bucket}.cos.{Region}.myqcloud.com` |

**配额**：plus/trial 10GB，pro/standard/legacy 及无订阅记录的存量团队 50GB，max/厂商团队 200GB。
订阅到期后只读（可下载，不能上传/删除）。只允许 `.db` / `.mdb` 工程文件。

**接口**（均需 `Authorization`）：

| 接口 | 说明 |
| --- | --- |
| `GET /api/cloud/status` | `enabled`、`readOnly`、`plan`、`quotaGb/quotaBytes`、`usedBytes`、`fileCount`、`maxFileSizeMb`、`projects` |
| `POST /api/cloud/files/prepare` | `{projectName, relativePath, size, sha256}` → `{objectKey, method, uploadUrl, expiresIn}` |
| `POST /api/cloud/files/complete` | 校验对象存在与配额后登记/覆盖，返回文件记录（COS 使用 HEAD 校验） |
| `GET /api/cloud/files?projectName=` | 团队文件列表 + 合计字节 |
| `GET /api/cloud/files/download?id=` | 预签名下载地址（订阅到期仍可下载） |
| `DELETE /api/cloud/files?id=` | 上传者或团队管理员删除；COS 删除失败时保留记录并返回 -105 |
| `PUT/GET /api/cloud/direct?...` | 仅 `Driver=local`：短期令牌直传/直下，不使用登录令牌 |

对象键为 `{KeyPrefix}/{team_id}/{project_name}/{relative_path}`，同一键重复上传即覆盖。
配额不足返回 -105 并带已用/配额；订阅到期返回 -808；数据库异常返回 -104。
