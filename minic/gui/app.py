from flask import Flask, render_template, request, jsonify, redirect, url_for
import subprocess
import os
import time
import signal
import re

app = Flask(__name__)

# Config
MINIC_BINARY = os.path.abspath(os.path.join(os.path.dirname(__file__), '../minic'))
ROOTFS_PATH = os.path.abspath(os.path.join(os.path.dirname(__file__), '../images/alpine'))

# Global State (In-memory for simplicity)
# List of dicts: { 'id': 'ctr-123', 'pid': 1234, 'cmd': '...', 'status': 'running' }
# List of dicts: { 'id': 'ctr-123', 'pid': 1234, 'cmd': '...', 'status': 'running'|'stopped' }
containers = []
history = []

@app.route('/')
def index():
    return render_template('index.html')

@app.route('/dashboard')
def dashboard():
    return render_template('dashboard.html')

@app.route('/containers')
def list_containers():
    global containers, history
    active_containers = []
    
    # Check status of each container
    for c in containers:
        try:
            # Check if process exists
            if os.path.exists(f"/proc/{c['pid']}"):
                active_containers.append(c)
            else:
                # It died, move to history
                c['status'] = 'stopped'
                history.insert(0, c) # Add to top
        except:
            pass
            
    containers = active_containers
    # Limit history to 10 items
    if len(history) > 10:
        history = history[:10]
        
    return jsonify({'active': containers, 'history': history})

@app.route('/stats/<container_id>')
def stats(container_id):
    # Read cgroup stats
    # Path: /sys/fs/cgroup/minic/<id>/memory.current
    path = f"/sys/fs/cgroup/minic/{container_id}/memory.current"
    mem_usage = 0
    try:
        with open(path, 'r') as f:
            mem_usage = int(f.read().strip())
    except:
        pass # maybe stopped
    return jsonify({'memory_bytes': mem_usage})

@app.route('/stop/<container_id>', methods=['POST'])
def stop_container(container_id):
    global containers
    target = next((c for c in containers if c['id'] == container_id), None)
    if target:
        # Kill command
        # sudo kill <PID> triggers cleanup in main.c
        subprocess.run(["sudo", "kill", str(target['pid'])])
        return jsonify({'success': True})
    return jsonify({'error': 'Not found'}), 404

import threading

def stream_logs(process, container_id):
    """Reads stdout/stderr from background process and prints to console"""
    try:
        # Read line by line
        for line in iter(process.stdout.readline, ''):
            print(f"[{container_id} STDOUT] {line.strip()}")
        
        # If stdout closes, check stderr
        err = process.stderr.read()
        if err:
            print(f"[{container_id} STDERR] {err.strip()}")
            
    except Exception as e:
        print(f"Error streaming logs for {container_id}: {e}")

@app.route('/run', methods=['POST'])
def run_container():
    cmd = request.form.get('cmd', 'sh')
    mem_limit = request.form.get('mem_limit', '100M')
    background = request.form.get('background') == 'true'
    
    if not cmd:
        return jsonify({'error': 'Command is required'}), 400

    command = [
        "sudo", MINIC_BINARY,
        "--rootfs", ROOTFS_PATH,
        "--cmd", cmd,
        "--mem-limit", mem_limit
    ]
    
    if background:
        # Run asynchronously
        try:
            process = subprocess.Popen(
                command, 
                stdout=subprocess.PIPE, 
                stderr=subprocess.PIPE,
                text=True,
                bufsize=1 # Line buffered
            )
            
            # Read first few lines carefully to get ID/PID
            container_id = None
            pid = None
            
            # We must read from stdout without blocking forever
            # But the C app prints ID immediately.
            start_time = time.time()
            initial_output = []
            
            while time.time() - start_time < 3:
                line = process.stdout.readline()
                if not line: break
                initial_output.append(line)
                print(f"[Init Log] {line.strip()}")
                
                m_id = re.search(r'Starting minic container: (ctr-\d+)', line)
                if m_id: container_id = m_id.group(1)
                
                m_pid = re.search(r'Container started with PID: (\d+)', line)
                if m_pid: 
                    pid = int(m_pid.group(1))
                    break 
            
            if container_id and pid:
                containers.append({
                    'id': container_id,
                    'pid': pid,
                    'cmd': cmd,
                    'status': 'running'
                })
                
                # Start a thread to keep consuming the logs so the pipe doesn't fill up
                # and so we can see output in the terminal
                t = threading.Thread(target=stream_logs, args=(process, container_id))
                t.daemon = True
                t.start()
                
                return jsonify({'success': True, 'id': container_id, 'pid': pid})
            else:
                # Failed to capture ID/PID
                # Consume rest of stderr
                err = process.stderr.read()
                full_log = "".join(initial_output)
                return jsonify({
                    'error': 'Failed to start background container (Could not retrieve ID/PID)', 
                    'stderr': err,
                    'stdout': full_log
                }), 500

        except Exception as e:
            return jsonify({'error': str(e)}), 500

    else:
        # Foreground mode (blocking)
        try:
            result = subprocess.run(command, capture_output=True, text=True, timeout=10)
            return jsonify({
                'stdout': result.stdout,
                'stderr': result.stderr,
                'returncode': result.returncode
            })
        except subprocess.TimeoutExpired:
            return jsonify({'error': 'Command timed out'}), 504
        except Exception as e:
            return jsonify({'error': str(e)}), 500

if __name__ == '__main__':
    if not os.path.exists(ROOTFS_PATH):
        print(f"Warning: Rootfs not found at {ROOTFS_PATH}. Run setup_rootfs.sh first.")
    app.run(debug=True, host='0.0.0.0', port=5000)
