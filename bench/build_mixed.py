"""SYNTHETIC code-switching set (bench/data/mixed) rendered with Piper TTS.

No open dataset covers German dictation with embedded English tech terms, so the
sentences below were written for this benchmark and are synthesised with
Piper (GPL-3.0 tool, test-only; voices: rhasspy/piper-voices).
  de-*: de_DE-thorsten-high (CC0 voice)   en-*: en_US-lessac-medium
Output per sentence: <name>.wav (16 kHz mono PCM16), <name>.txt (reference),
<name>.vocab (technical terms exactly as spelled in the reference).
"""
import os, sys
import numpy as np
import soundfile as sf
from scipy.signal import resample_poly
from piper import PiperVoice

ROOT = os.path.dirname(os.path.abspath(__file__)).replace("\\", "/")
OUT = ROOT + "/data/mixed"
TTS = ROOT + "/tts"

DE = [
 ("Kannst du bitte den Pull Request reviewen und danach den Kubernetes Cluster neu deployen?", ["Pull Request", "Kubernetes", "Cluster"]),
 ("Im Branch feature/login-refactor habe ich den OAuth Flow auf PKCE umgestellt.", ["feature/login-refactor", "OAuth", "PKCE"]),
 ("Der Service schickt bei jedem Fehler einen Webhook in den Slack Channel.", ["Webhook", "Slack"]),
 ("Bitte füg im Dockerfile einen Healthcheck hinzu und pinne das Base Image auf eine feste Version.", ["Dockerfile", "Healthcheck", "Base Image"]),
 ("Die Unit Tests laufen mit pytest, aber die Integration Tests brechen im CI immer wieder ab.", ["pytest", "CI"]),
 ("Ich glaube, der Memory Leak kommt vom useEffect Hook in der Dashboard Komponente.", ["useEffect"]),
 ("Kannst du die GraphQL Mutation für das Profil Update anpassen und den Typ UserProfileInput verwenden?", ["GraphQL", "UserProfileInput"]),
 ("Vergiss nicht, die Environment Variable DATABASE_URL in der Staging Umgebung zu setzen.", ["DATABASE_URL", "Staging"]),
 ("Die PostgreSQL Datenbank braucht einen neuen Index auf der Spalte created_at.", ["PostgreSQL", "created_at"]),
 ("Wir sollten das Terraform Modul für den S3 Bucket um eine Lifecycle Rule erweitern.", ["Terraform", "S3", "Lifecycle Rule"]),
 ("Die Race Condition im Scheduler müssen wir mit einem Mutex oder einem Advisory Lock beheben.", ["Race Condition", "Mutex", "Advisory Lock"]),
 ("Schreib bitte eine Commit Message mit dem Text fix null pointer in parser und push sie auf den main Branch.", ["Commit Message", "main"]),
 ("Ich habe das Feature Flag für den neuen Checkout Flow im LaunchDarkly Dashboard aktiviert.", ["Feature Flag", "LaunchDarkly"]),
 ("Die React Komponente rendert zweimal, weil der State im StrictMode doppelt initialisiert wird.", ["React", "StrictMode"]),
 ("Bitte führe npm run lint und npm run typecheck aus, bevor du den Merge Request erstellst.", ["npm run lint", "npm run typecheck", "Merge Request"]),
 ("Die API Gateway Logs zeigen 503 Fehler, vermutlich wegen des Load Balancers.", ["API Gateway", "Load Balancer"]),
 ("Setz bitte die Timeout Konfiguration im nginx conf auf sechzig Sekunden.", ["nginx", "Timeout"]),
 ("Der Kafka Consumer verarbeitet keine Messages mehr, seit der Broker neu gestartet wurde.", ["Kafka", "Consumer", "Broker"]),
 ("Wir brauchen einen Redis Cache für die Session Daten, damit der Login schneller wird.", ["Redis", "Session"]),
 ("Kannst du die Funktion parse_config umbenennen und die Typannotation mit mypy prüfen?", ["parse_config", "mypy"]),
 ("Das Secret für den GitHub Actions Workflow ist abgelaufen, bitte erneuere den Token.", ["GitHub Actions", "Workflow", "Token"]),
 ("Im Frontend nutzen wir Tailwind CSS, aber die Dark Mode Klassen fehlen in der Navbar.", ["Tailwind CSS", "Dark Mode", "Navbar"]),
 ("Der Docker Container startet nicht, weil das Entrypoint Skript keine Execute Rechte hat.", ["Docker", "Entrypoint"]),
 ("Bitte schreib einen Unit Test für die Methode calculateInvoiceTotal und mock die Datenbank Verbindung.", ["calculateInvoiceTotal"]),
]

EN = [
 ("Run kubectl rollout restart deployment api-gateway in the staging namespace.", ["kubectl", "api-gateway"]),
 ("The PostgreSQL migration added a foreign key on the orders table, so the pytest fixtures must truncate in the right order.", ["PostgreSQL", "pytest"]),
 ("Use useEffect with an AbortController to cancel the fetch when the component unmounts.", ["useEffect", "AbortController"]),
 ("The OAuth flow uses PKCE, so the redirect URI must match the config in our GraphQL gateway.", ["OAuth", "PKCE", "GraphQL"]),
 ("The Terraform plan shows the S3 bucket policy will be replaced, so review the IAM role first.", ["Terraform", "S3", "IAM"]),
 ("Add a pytest parametrize decorator to the test_parse_config function.", ["pytest", "test_parse_config"]),
 ("Set the environment variable NODE_ENV to production before you run npm run build.", ["NODE_ENV", "npm run build"]),
 ("The Redux selector recomputes on every render because the useSelector hook gets a new object each time.", ["Redux", "useSelector"]),
 ("The GitHub Actions pipeline runs, but the docker-compose file mounts the volume in the wrong place.", ["GitHub Actions", "docker-compose"]),
 ("Grep the codebase for TODO comments and FIXME tags in src/utils/date_helpers.ts.", ["TODO", "FIXME", "date_helpers.ts"]),
 ("Our FastAPI endpoint returns a 422 whenever the Pydantic model rejects the JSON body.", ["FastAPI", "Pydantic"]),
 ("Before you merge, run git rebase onto origin main and then push with force-with-lease.", ["git rebase", "origin main", "force-with-lease"]),
]

def synth(voice, text):
    chunks = [np.frombuffer(c.audio_int16_bytes, dtype=np.int16) for c in voice.synthesize(text)]
    audio = np.concatenate(chunks).astype(np.float32) / 32768.0
    # 22050 Hz -> 16000 Hz (exact rational resampling)
    audio = resample_poly(audio, 320, 441)
    return np.clip(audio, -1.0, 1.0)

def main():
    os.makedirs(OUT, exist_ok=True)
    voices = {
        "de": PiperVoice.load(TTS + "/de_DE-thorsten-high.onnx", TTS + "/de_DE-thorsten-high.onnx.json"),
        "en": PiperVoice.load(TTS + "/en_US-lessac-medium.onnx", TTS + "/en_US-lessac-medium.onnx.json"),
    }
    jobs = [("de", i, t, v) for i, (t, v) in enumerate(DE, 1)] + [("en", i, t, v) for i, (t, v) in enumerate(EN, 1)]
    total = 0.0
    for lang, i, text, vocab in jobs:
        name = f"synth-{lang}-{i:02d}"
        audio = synth(voices[lang], text)
        sf.write(f"{OUT}/{name}.wav", audio, 16000, subtype="PCM_16")
        with open(f"{OUT}/{name}.txt", "w", encoding="utf-8", newline="\n") as f:
            f.write(text + "\n")
        with open(f"{OUT}/{name}.vocab", "w", encoding="utf-8", newline="\n") as f:
            f.write("\n".join(vocab) + "\n")
        total += len(audio) / 16000
    print("sentences:", len(jobs), "minutes:", round(total / 60, 2), file=sys.stderr)

if __name__ == "__main__":
    main()
