import eventlet
eventlet.monkey_patch()

from flask import Flask, render_template, request, jsonify
from flask_socketio import SocketIO, emit, disconnect
import subprocess
import os
import pty
import select
import termios
import struct
import fcntl
import signal

app = Flask(__name__)
app.config['SECRET_KEY'] = 'secret!'
socketio = SocketIO(app, async_mode='eventlet')

# Config
BASE_DIR = os.path.dirname(os.path.abspath(__file__))
MINIC_BINARY = os.path.abspath(os.path.join(BASE_DIR, '../minic'))
ROOTFS_PATH = os.path.abspath(os.path.join(BASE_DIR, '../images/alpine'))

# Store pty fds per session
# session_id -> { 'fd': int, 'pid': int }
sessions = {}

@app.route('/')
def index():
    return render_template('terminal.html')

@app.route('/health')
def health():
    return jsonify({'status': 'ok'})

@socketio.on('connect')
def handle_connect():
    print(f"Client connected: {request.sid}")

@socketio.on('disconnect')
def handle_disconnect():
    print(f"Client disconnected: {request.sid}")
    cleanup_session(request.sid)

def cleanup_session(sid):
    if sid in sessions:
        try:
            fd = sessions[sid]['fd']
            pid = sessions[sid]['pid']
            os.close(fd)
            # Kill the process group to ensure minic and its child are gone
            os.kill(pid, signal.SIGTERM)
        except:
            pass
        del sessions[sid]

def read_and_forward_pty_output(sid, fd):
    """Reads from PTY master and sends to client via websocket"""
    print(f"Started reading PTY for {sid}")
    try:
        while True:
            # Wait for data to be available
            # 0.1s timeout to check if session still exists
            r, _, _ = select.select([fd], [], [], 0.1)
            if fd in r:
                try:
                    data = os.read(fd, 1024)
                    if not data:
                        break # EOF
                    socketio.emit('output', {'data': data.decode('utf-8', errors='ignore')}, room=sid)
                except OSError:
                    break
            
            # Check if session killed
            if sid not in sessions:
                break
    except Exception as e:
        print(f"Error reading PTY: {e}")
    finally:
        socketio.emit('exit', {}, room=sid)

@socketio.on('start_terminal')
def start_terminal(data):
    sid = request.sid
    if sid in sessions:
        return
    
    cmd = data.get('cmd', '/bin/sh')
    cols = data.get('cols', 80)
    rows = data.get('rows', 24)

    # Fork PTY
    # pid = 0 (child), pid > 0 (parent)
    pid, fd = pty.fork()

    if pid == 0:
        # Child process: Exec minic
        # We need to set window size here or parent can do it
        # Environment
        env = os.environ.copy()
        env["TERM"] = "xterm-256color"
        
        # Prepare valid args
        # minic will run "/bin/sh -c <cmd>"
        # If we want an interactive shell, we pass "/bin/sh" or "bash"
        if os.geteuid() != 0:
             print("Error: Server must be run as root to create containers.")
             os._exit(1)

        argv = [
            MINIC_BINARY,
            "--rootfs", ROOTFS_PATH,
            "--cmd", cmd, 
            "--mem-limit", "200M" # Default limit
        ]
        
        try:
            # Execute minic directly
            os.execvpe(argv[0], argv, env)
        except Exception as e:
            print(f"Failed to exec: {e}")
            os._exit(1)
    else:
        # Parent process (Flask/eventlet)
        sessions[sid] = {'fd': fd, 'pid': pid}
        
        # Set initial window size
        set_winsize(fd, rows, cols)
        
        # Start background task to read output
        socketio.start_background_task(target=read_and_forward_pty_output, sid=sid, fd=fd)

@socketio.on('input')
def handle_input(data):
    sid = request.sid
    if sid in sessions:
        fd = sessions[sid]['fd']
        try:
            os.write(fd, data['data'].encode('utf-8'))
        except OSError:
            pass

@socketio.on('resize')
def handle_resize(data):
    sid = request.sid
    if sid in sessions:
        fd = sessions[sid]['fd']
        set_winsize(fd, data['rows'], data['cols'])

def set_winsize(fd, rows, cols):
    try:
        winsize = struct.pack("HHHH", rows, cols, 0, 0)
        fcntl.ioctl(fd, termios.TIOCSWINSZ, winsize)
    except:
        pass

if __name__ == '__main__':
    if not os.path.exists(ROOTFS_PATH):
        print(f"[Warn] Rootfs not found at {ROOTFS_PATH}")
    
    print("Starting Web Terminal Server on port 5000...")
    socketio.run(app, debug=True, host='0.0.0.0', port=5000)
