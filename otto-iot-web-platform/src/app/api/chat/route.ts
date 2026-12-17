import { NextResponse } from 'next/server';
import { askAi, offlineReply, type AiTurn } from '@/lib/ai';
import { getAiConfig, getMqttConfig } from '@/lib/config';
import { stripForSpeech } from '@/lib/text';
import { latestSensors, latestWeather, publish } from '@/lib/mqtt-bridge';

export const runtime = 'nodejs';
export const dynamic = 'force-dynamic';

interface Body {
  text?: string;
  history?: AiTurn[];
  /** ส่งท่าทาง/คำพูดไปยังหุ่นผ่าน MQTT หรือไม่ (ค่าเริ่มต้น: ส่ง) */
  sendToRobot?: boolean;
}

export async function POST(request: Request) {
  let body: Body;
  try {
    body = (await request.json()) as Body;
  } catch {
    return NextResponse.json({ ok: false, error: 'รูปแบบ JSON ไม่ถูกต้อง' }, { status: 400 });
  }

  const text = (body.text ?? '').trim();
  if (!text) return NextResponse.json({ ok: false, error: 'กรุณาพิมพ์ข้อความ' }, { status: 400 });

  const aiCfg = getAiConfig();
  const history = Array.isArray(body.history)
    ? body.history
        .filter((t) => t && (t.role === 'user' || t.role === 'assistant') && typeof t.content === 'string')
        .map((t) => ({ role: t.role, content: t.content.slice(0, 2000) }))
    : [];

  let reply;
  let aiError: string | null = null;
  try {
    reply = await askAi(text, history, { weather: latestWeather(), sensors: latestSensors() });
  } catch (err) {
    aiError = err instanceof Error ? err.message : 'เรียก AI ไม่สำเร็จ';
    reply = offlineReply(text);
  }

  // ส่งคำพูดและท่าทางไปให้ออตโต้บอทผ่าน MQTT (คนละ topic ตามที่ตั้งค่าไว้)
  const published: { topic: string; ok: boolean; error?: string }[] = [];
  const motionId = reply.motion ? crypto.randomUUID() : undefined;
  let motionSent = false;
  if (body.sendToRobot !== false) {
    const topics = getMqttConfig().topics;
    const jobs: { topic: string; payload: object }[] = [];
    // ผู้ใช้ขอพยากรณ์อากาศ → ให้ Node-RED ดึงข้อมูล แล้วรายงานกลับมาทาง topic weather
    if (reply.weather && topics.weatherRequest) {
      jobs.push({ topic: topics.weatherRequest, payload: { from: 'web', ts: Date.now() } });
    }
    // ส่งท่าทางก่อน หุ่นจะตอบ id นี้กลับมาทาง motionStart ตอนมอเตอร์เริ่มขยับ แล้วจึงเริ่มพูด
    // "screen" บอกให้หุ่นแสดงหน้าค่าเซนเซอร์/นาฬิกา/อากาศ ตรงกับเรื่องที่ตอบ
    if (reply.motion || reply.screen) {
      jobs.push({
        topic: topics.motion,
        payload: {
          motion: reply.motion?.motion,
          face: reply.motion?.face ?? reply.face,
          screen: reply.screen,
          id: motionId,
          ts: Date.now(),
        },
      });
    }
    jobs.push(
      // ส่งข้อความที่ตัดอิโมจิแล้วให้หุ่น เพราะหุ่นจะเอาไปอ่านออกเสียงต่อ
      {
        topic: topics.speech,
        payload: { text: stripForSpeech(reply.speech), face: reply.face, lang: 'th-TH', motionId, ts: Date.now() },
      },
    );
    for (const job of jobs) {
      try {
        await publish(job.topic, job.payload);
        published.push({ topic: job.topic, ok: true });
        if (job.topic === topics.motion && reply.motion) motionSent = true;
      } catch (err) {
        published.push({
          topic: job.topic,
          ok: false,
          error: err instanceof Error ? err.message : 'ส่งไม่สำเร็จ',
        });
      }
    }
  }

  return NextResponse.json({
    ok: true,
    reply: { speech: reply.speech, face: reply.face, motion: reply.motion ?? null, weather: reply.weather ?? false, screen: reply.screen ?? null },
    offline: !aiCfg.configured || Boolean(aiError),
    aiError,
    published,
    /** มีค่าเมื่อส่งท่าทางไปแล้ว ให้รอหุ่นเริ่มขยับก่อนค่อยพูด */
    motionId: motionSent ? motionId : null,
  });
}
