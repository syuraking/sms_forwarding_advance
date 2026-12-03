#include "sms_process.h"
#include "web_handlers.h"
#include "modem.h"
#include "web_handlers.h"
#include "push.h"
#include "web_handlers.h"

// 初始化长短信缓存
void initConcatBuffer() {
  for (int i = 0; i < MAX_CONCAT_MESSAGES; i++) {
    concatBuffer[i].inUse = false;
    concatBuffer[i].receivedParts = 0;
    for (int j = 0; j < MAX_CONCAT_PARTS; j++) {
      concatBuffer[i].parts[j].valid = false;
      concatBuffer[i].parts[j].text = "";
    }
  }
}

// 查找或创建长短信缓存槽位
int findOrCreateConcatSlot(int refNumber, const char* sender, int totalParts) {
  // 先查找是否已存在
  for (int i = 0; i < MAX_CONCAT_MESSAGES; i++) {
    if (concatBuffer[i].inUse && 
        concatBuffer[i].refNumber == refNumber &&
        concatBuffer[i].sender.equals(sender)) {
      return i;
    }
  }
  
  // 查找空闲槽位
  for (int i = 0; i < MAX_CONCAT_MESSAGES; i++) {
    if (!concatBuffer[i].inUse) {
      concatBuffer[i].inUse = true;
      concatBuffer[i].refNumber = refNumber;
      concatBuffer[i].sender = String(sender);
      concatBuffer[i].totalParts = totalParts;
      concatBuffer[i].receivedParts = 0;
      concatBuffer[i].firstPartTime = millis();
      for (int j = 0; j < MAX_CONCAT_PARTS; j++) {
        concatBuffer[i].parts[j].valid = false;
        concatBuffer[i].parts[j].text = "";
      }
      return i;
    }
  }
  
  // 没有空闲槽位，查找最老的槽位覆盖
  int oldestSlot = 0;
  unsigned long oldestTime = concatBuffer[0].firstPartTime;
  for (int i = 1; i < MAX_CONCAT_MESSAGES; i++) {
    if (concatBuffer[i].firstPartTime < oldestTime) {
      oldestTime = concatBuffer[i].firstPartTime;
      oldestSlot = i;
    }
  }
  
  // 覆盖最老的槽位
  logCaptureLn(String("⚠️ 长短信缓存已满，覆盖最老的槽位"));
  concatBuffer[oldestSlot].inUse = true;
  concatBuffer[oldestSlot].refNumber = refNumber;
  concatBuffer[oldestSlot].sender = String(sender);
  concatBuffer[oldestSlot].totalParts = totalParts;
  concatBuffer[oldestSlot].receivedParts = 0;
  concatBuffer[oldestSlot].firstPartTime = millis();
  for (int j = 0; j < MAX_CONCAT_PARTS; j++) {
    concatBuffer[oldestSlot].parts[j].valid = false;
    concatBuffer[oldestSlot].parts[j].text = "";
  }
  return oldestSlot;
}

// 合并长短信各分段
String assembleConcatSms(int slot) {
  String result = "";
  for (int i = 0; i < concatBuffer[slot].totalParts; i++) {
    if (concatBuffer[slot].parts[i].valid) {
      result += concatBuffer[slot].parts[i].text;
    } else {
      result += "[缺失分段" + String(i + 1) + "]";
    }
  }
  return result;
}

// 清空长短信槽位
void clearConcatSlot(int slot) {
  concatBuffer[slot].inUse = false;
  concatBuffer[slot].receivedParts = 0;
  concatBuffer[slot].sender = "";
  concatBuffer[slot].timestamp = "";
  for (int j = 0; j < MAX_CONCAT_PARTS; j++) {
    concatBuffer[slot].parts[j].valid = false;
    concatBuffer[slot].parts[j].text = "";
  }
}

// 检查长短信超时并转发
void checkConcatTimeout() {
  unsigned long now = millis();
  for (int i = 0; i < MAX_CONCAT_MESSAGES; i++) {
    if (concatBuffer[i].inUse) {
      if (now - concatBuffer[i].firstPartTime >= CONCAT_TIMEOUT_MS) {
        logCaptureLn(String("⏰ 长短信超时，强制转发不完整消息"));
        logCaptureF("  参考号: %d, 已收到: %d/%d\n", 
                      concatBuffer[i].refNumber,
                      concatBuffer[i].receivedParts,
                      concatBuffer[i].totalParts);
        
        // 合并已收到的分段
        String fullText = assembleConcatSms(i);
        
        // 处理短信内容
        processSmsContent(concatBuffer[i].sender.c_str(), 
                         fullText.c_str(), 
                         concatBuffer[i].timestamp.c_str());
        
        // 清空槽位
        clearConcatSlot(i);
      }
    }
  }
}

// 读取串口一行（含回车换行），返回行字符串，无新行时返回空
String readSerialLine(HardwareSerial& port) {
  static char lineBuf[SERIAL_BUFFER_SIZE];
  static int linePos = 0;

  while (port.available()) {
    char c = port.read();
    if (c == '\n') {
      lineBuf[linePos] = 0;
      String res = String(lineBuf);
      linePos = 0;
      return res;
    } else if (c != '\r') {  // 跳过\r
      if (linePos < SERIAL_BUFFER_SIZE - 1)
        lineBuf[linePos++] = c;
      else
        linePos = 0;  //超长报错保护，重头计
    }
  }
  return "";
}

// 检查字符串是否为有效的十六进制PDU数据
bool isHexString(const String& str) {
  if (str.length() == 0) return false;
  for (unsigned int i = 0; i < str.length(); i++) {
    char c = str.charAt(i);
    if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f'))) {
      return false;
    }
  }
  return true;
}

// 检查发送者是否在号码黑名单中
bool isInNumberBlackList(const char* sender) {
  if (config.numberBlackList.length() == 0) return false;

  String originalSender = String(sender);
  bool has86 = originalSender.startsWith("+86");
  String strippedSender = has86 ? originalSender.substring(3) : "";

  int listLen = (int)config.numberBlackList.length();

  int start = 0;
  while (start <= listLen) {
    int end = config.numberBlackList.indexOf('\n', start);
    if (end == -1) end = listLen;

    String line = config.numberBlackList.substring(start, end);
    line.trim();

    if (line.length() > 0 && (line.equals(originalSender) || (has86 && line.equals(strippedSender)))) {
      return true;
    }

    start = end + 1;
  }

  return false;
}

// 检查发送者是否为管理员
bool isAdmin(const char* sender) {
  if (config.adminPhone.length() == 0) return false;
  
  // 去除可能的国际区号前缀进行比较
  String senderStr = String(sender);
  String adminStr = config.adminPhone;
  
  // 去除+86前缀
  if (senderStr.startsWith("+86")) {
    senderStr = senderStr.substring(3);
  }
  if (adminStr.startsWith("+86")) {
    adminStr = adminStr.substring(3);
  }
  
  return senderStr.equals(adminStr);
}

// 处理管理员命令
void processAdminCommand(const char* sender, const char* text) {
  String cmd = String(text);
  cmd.trim();
  
  logCaptureLn(String("处理管理员命令: " + cmd));
  
  // 处理 SMS:号码:内容 命令
  if (cmd.startsWith("SMS:")) {
    int firstColon = cmd.indexOf(':');
    int secondColon = cmd.indexOf(':', firstColon + 1);
    
    if (secondColon > firstColon + 1) {
      String targetPhone = cmd.substring(firstColon + 1, secondColon);
      String smsContent = cmd.substring(secondColon + 1);
      
      targetPhone.trim();
      smsContent.trim();
      
      logCaptureLn(String("目标号码: " + targetPhone));
      logCaptureLn(String("短信内容: " + smsContent));
      
      bool success = sendSMS(targetPhone.c_str(), smsContent.c_str());
      
      // 发送邮件通知结果
      String subject = success ? "短信发送成功" : "短信发送失败";
      String body = "管理员命令执行结果:\n";
      body += "命令: " + cmd + "\n";
      body += "目标号码: " + targetPhone + "\n";
      body += "短信内容: " + smsContent + "\n";
      body += "执行结果: " + String(success ? "成功" : "失败");
      
      sendEmailNotification(subject.c_str(), body.c_str());
    } else {
      logCaptureLn(String("SMS命令格式错误"));
      sendEmailNotification("命令执行失败", "SMS命令格式错误，正确格式: SMS:号码:内容");
    }
  }
  // 处理 RESET 命令
  else if (cmd.equals("RESET")) {
    logCaptureLn(String("执行RESET命令"));
    
    // 先发送邮件通知（因为重启后就发不了了）
    sendEmailNotification("重启命令已执行", "收到RESET命令，即将重启模组和ESP32...");
    
    // 重启模组
    resetModule();
    
    // 重启ESP32
    logCaptureLn(String("正在重启ESP32..."));
    delay(1000);
    ESP.restart();
  }
  else {
    logCaptureLn(String("未知命令: " + cmd));
  }
}

// 处理最终的短信内容（管理员命令检查和转发）
void processSmsContent(const char* sender, const char* text, const char* timestamp) {
  logCaptureLn(String("=== 处理短信内容 ==="));
  logCaptureLn(String("发送者: " + String(sender)));
  logCaptureLn(String("时间戳: " + String(timestamp)));
  logCaptureLn(String("内容: " + String(text)));
  logCaptureLn(String("===================="));

  // 检查是否在号码黑名单中
  if (isInNumberBlackList(sender)) {
    logCaptureLn(String("发送者在号码黑名单中，忽略该短信"));
    return;
  }

  // 检查是否为管理员命令
  if (isAdmin(sender)) {
    logCaptureLn(String("收到管理员短信，检查命令..."));
    String smsText = String(text);
    smsText.trim();
    
    // 检查是否为命令格式
    if (smsText.startsWith("SMS:") || smsText.equals("RESET")) {
      processAdminCommand(sender, text);
      // 命令已处理，不再发送普通通知邮件
      return;
    }
  }

  // 发送通知http（推送到所有启用的通道）
  sendSMSToServer(sender, text, timestamp);
  // 发送通知邮件
  String subject = ""; subject+="短信";subject+=sender;subject+=",";subject+=text;
  String body = ""; body+="来自：";body+=sender;body+="，时间：";body+=timestamp;body+="，内容：";body+=text;
  sendEmailNotification(subject.c_str(), body.c_str());
}

// ---- 来电提醒（挂断后推送）：状态一律以 +CLCC 为准 ----
// +CLCC: <idx>,<dir>,<stat>,<mode>,<mpty>,"<number>",<type>,...  dir=1 为来电，stat=4 振铃、5 呼叫等待；
// 通话列表里不再有来电，就是对方已挂断。
//
// 来电的开始与结束都只看 +CLCC，不再用「多久没收到 RING」去猜：
//  - 模组主动上报的 +CLCC：stat=4/5 标记来电开始并记下号码，状态变成断开则立即结束；
//  - RING / +CLIP / NO CARRIER / BUSY 只是「该查一下了」的线索，触发立即查询；
//  - 来电期间每 CALL_POLL_MS 发一次 AT+CLCC 主动查询通话列表：列表里还有来电就继续等，
//    没有了就结束并推送一次（有些模组挂断时不主动上报任何东西）。
#define CALL_POLL_MS 2000UL     // 来电期间查询 AT+CLCC 的间隔
#define CALL_POLL_FAIL_MAX 15   // 连续这么多次查不到应答（约 30 秒）就放弃，避免一直卡在来电状态
#define CALL_NO_CALL_MAX 3      // 有线索但连续这么多次列表里都没有来电，当作误报

static void processUrcLine(const String& line);  // 前向声明：AT+CLCC 查询期间读到的其它行也走这里

static bool callActive = false;         // 已确认有一通来电在进行
static String callNumber = "";
static bool callWatch = false;          // 正在用 AT+CLCC 盯着（有线索或有来电）
static unsigned long callNextPollMs = 0;
static int callFails = 0;
static int callMisses = 0;

// 取行内第一个双引号里的内容作为来电号码（可能为空串）
static String extractQuoted(const String& line) {
  int q1 = line.indexOf('"');
  if (q1 < 0) return "";
  int q2 = line.indexOf('"', q1 + 1);
  if (q2 < 0) return "";
  return line.substring(q1 + 1, q2);
}

// 有线索：马上去查一次 AT+CLCC（已经在盯着就只是提前下一次查询）
static void callWake() {
  if (!callWatch) {
    callWatch = true;
    callFails = 0;
    callMisses = 0;
  }
  callNextPollMs = 0;
}

// 标记来电进行中，记下号码（如果有）
static void callMark(const String& number) {
  if (!callActive) {
    callActive = true;
    callNumber = "";
    logCaptureLn(String("来电响铃中，挂断后推送号码"));
  }
  if (number.length() > 0) callNumber = number;
}

// 结束当前来电并推送（没有进行中的来电则什么都不做）
static void callFinish(const char* why) {
  callWatch = false;
  if (!callActive) return;
  callActive = false;
  String number = callNumber;
  callNumber = "";
  logCaptureLn(String("来电结束（") + why + "）: " + (number.length() > 0 ? number : String("（号码未显示）")));

  if (number.length() > 0 && isInNumberBlackList(number.c_str())) {
    logCaptureLn(String("来电号码在黑名单中，忽略该来电"));
    return;
  }

  String shown = number.length() > 0 ? number : String("未知号码（号码未显示）");
  // 设备时区未设置（UTC），这里按东八区显示；时间还没同步成功就留空
  String ts = "";
  time_t now = time(nullptr);
  if (now >= 100000) {
    now += 8 * 3600;
    struct tm t;
    gmtime_r(&now, &t);
    char buf[24];
    strftime(buf, sizeof(buf), "%y/%m/%d %H:%M:%S", &t);
    ts = String(buf);
  }
  String message = String("来电号码: ") + shown + "（对方已挂断）";

  sendSMSToServer("来电提醒", message.c_str(), ts.c_str());
  String subject = String("来电提醒 ") + shown;
  String body = message + "，时间：" + ts;
  sendEmailNotification(subject.c_str(), body.c_str());
}

// 解析一行 +CLCC，取出 dir / stat；格式不对返回 false
static bool parseClccLine(const String& line, int& dir, int& stat) {
  int idx = 0;
  dir = -1;
  stat = -1;
  return sscanf(line.c_str(), "+CLCC: %d,%d,%d", &idx, &dir, &stat) == 3;
}

// 在 AT+CLCC 的应答里找来电（dir=1 且 stat 为 0..5），返回是否存在，number 为第一条来电的号码
static bool clccFindIncoming(const String& resp, String& number) {
  number = "";
  bool found = false;
  int pos = 0;
  while (pos < (int)resp.length()) {
    int eol = resp.indexOf('\n', pos);
    if (eol < 0) eol = resp.length();
    String line = resp.substring(pos, eol);
    pos = eol + 1;
    int dir, stat;
    if (!line.startsWith("+CLCC:") || !parseClccLine(line, dir, stat)) continue;
    if (dir != 1 || stat < 0 || stat > 5) continue;
    found = true;
    if (number.length() == 0) number = extractQuoted(line);
  }
  return found;
}

// 发 AT+CLCC 并收集应答里的 +CLCC 行；其它行（短信 +CMT、PDU、注册状态等）原样交给 processUrcLine，
// 来电期间不会因为这次查询丢短信。返回 false 表示超时或模组报错。
static bool pollClcc(String& resp) {
  resp = "";
  Serial1.println("AT+CLCC");
  unsigned long start = millis();
  while (millis() - start < 1500) {
    String line = readSerialLine(Serial1);
    if (line.length() == 0) {
      server.handleClient();
      continue;
    }
    if (line == "AT+CLCC") continue;  // 回显
    if (line.startsWith("+CLCC:")) {
      resp += line + "\n";
      continue;
    }
    if (line == "OK") return true;
    if (line.startsWith("ERROR") || line.startsWith("+CME ERROR")) return false;
    processUrcLine(line);
  }
  return false;
}

// 处理来电相关的 URC 行；返回 true 表示这行已被消费（也避免它打断正在等待的 PDU）
static bool handleCallLine(const String& line) {
  if (line.startsWith("+CLCC:")) {
    // 模组主动上报的 +CLCC（实测 ML307 来电时会发）
    int dir, stat;
    if (parseClccLine(line, dir, stat) && dir == 1) {
      if (stat == 4 || stat == 5) {  // 振铃 / 呼叫等待：来电开始
        callMark(extractQuoted(line));
        callWake();
      } else if (stat < 0 || stat > 5) {  // 标准状态是 0..5，其它（如 6=断开）视为已结束
        callFinish("通话状态变化");
      }
    }
    return true;
  }
  // 这些只是「该查一下了」的线索，不直接决定状态
  if (line.startsWith("RING") || line.startsWith("+CLIP:") || line.startsWith("NO CARRIER") ||
      line.startsWith("BUSY") || line.startsWith("VOICE CALL: END")) {
    callWake();
    return true;
  }
  return false;
}

// 来电期间定时查询 AT+CLCC（在 loop 里调用）
void checkCallMonitor() {
  if (!callWatch || millis() < callNextPollMs) return;
  callNextPollMs = millis() + CALL_POLL_MS;

  String resp;
  if (pollClcc(resp)) {
    callFails = 0;
    String number;
    if (clccFindIncoming(resp, number)) {
      callMisses = 0;
      callMark(number);
    } else if (callActive) {
      callFinish("来电已结束");  // 通话列表里已经没有来电了
    } else if (++callMisses >= CALL_NO_CALL_MAX) {
      callWatch = false;  // 线索没有对应的来电，放弃
    }
  } else if (++callFails >= CALL_POLL_FAIL_MAX) {
    callFinish("查询通话列表无应答");
    callWatch = false;
  }
}

// 处理URC和PDU
static enum { IDLE,
              WAIT_PDU } state = IDLE;

// 处理模组输出的一行（URC / PDU）。AT+CLCC 查询期间读到的其它行也从这里走。
static void processUrcLine(const String& line) {
  // 打印到调试串口
  logCaptureLn(String("Debug> " + line));

  // 来电相关的行单独处理（不走短信状态机，也不会打断正在等待的 PDU）
  if (handleCallLine(line)) return;

  if (state == IDLE) {
    // 检测到短信上报URC头
    if (line.startsWith("+CMT:")) {
      logCaptureLn(String("检测到+CMT，等待PDU数据..."));
      state = WAIT_PDU;
    }
  } else if (state == WAIT_PDU) {
    // 跳过空行
    if (line.length() == 0) {
      return;
    }
    
    // 如果是十六进制字符串，认为是PDU数据
    if (isHexString(line)) {
      logCaptureLn(String("收到PDU数据: " + line));
      logCaptureLn(String("PDU长度: " + String(line.length()) + " 字符"));
      
      // 解析PDU
      if (!pdu.decodePDU(line.c_str())) {
        logCaptureLn(String("❌ PDU解析失败！"));
      } else {
        logCaptureLn(String("✓ PDU解析成功"));
        logCaptureLn(String("=== 短信内容 ==="));
        logCaptureLn(String("发送者: " + String(pdu.getSender())));
        logCaptureLn(String("时间戳: " + String(pdu.getTimeStamp())));
        logCaptureLn(String("内容: " + String(pdu.getText())));
        
        // 获取长短信信息
        int* concatInfo = pdu.getConcatInfo();
        int refNumber = concatInfo[0];
        int partNumber = concatInfo[1];
        int totalParts = concatInfo[2];
        
        logCaptureF("长短信信息: 参考号=%d, 当前=%d, 总计=%d\n", refNumber, partNumber, totalParts);
        logCaptureLn(String("==============="));

        // 判断是否为长短信
        if (totalParts > 1 && partNumber > 0) {
          // 这是长短信的一部分
          logCaptureF("📧 收到长短信分段 %d/%d\n", partNumber, totalParts);
          
          // 查找或创建缓存槽位
          int slot = findOrCreateConcatSlot(refNumber, pdu.getSender(), totalParts);
          
          // 存储该分段（partNumber从1开始，数组从0开始）
          int partIndex = partNumber - 1;
          if (partIndex >= 0 && partIndex < MAX_CONCAT_PARTS) {
            if (!concatBuffer[slot].parts[partIndex].valid) {
              concatBuffer[slot].parts[partIndex].valid = true;
              concatBuffer[slot].parts[partIndex].text = String(pdu.getText());
              concatBuffer[slot].receivedParts++;
              
              // 如果是第一个收到的分段，保存时间戳
              if (concatBuffer[slot].receivedParts == 1) {
                concatBuffer[slot].timestamp = String(pdu.getTimeStamp());
              }
              
              logCaptureF("  已缓存分段 %d，当前已收到 %d/%d\n", 
                           partNumber, 
                           concatBuffer[slot].receivedParts, 
                           totalParts);
            } else {
              logCaptureF("  ⚠️ 分段 %d 已存在，跳过\n", partNumber);
            }
          }
          
          // 检查是否已收齐所有分段
          if (concatBuffer[slot].receivedParts >= totalParts) {
            logCaptureLn(String("✅ 长短信已收齐，开始合并转发"));
            
            // 合并所有分段
            String fullText = assembleConcatSms(slot);
            
            // 处理完整短信
            processSmsContent(concatBuffer[slot].sender.c_str(), 
                             fullText.c_str(), 
                             concatBuffer[slot].timestamp.c_str());
            
            // 清空槽位
            clearConcatSlot(slot);
          }
        } else {
          // 普通短信，直接处理
          processSmsContent(pdu.getSender(), pdu.getText(), pdu.getTimeStamp());
        }
      }
      
      // 返回IDLE状态
      state = IDLE;
    } 
    // 如果是其他内容（OK、ERROR等），也返回IDLE
    else {
      logCaptureLn(String("收到非PDU数据，返回IDLE状态"));
      state = IDLE;
    }
  }
}

void checkSerial1URC() {
  String line = readSerialLine(Serial1);
  if (line.length() == 0) return;
  processUrcLine(line);
}
