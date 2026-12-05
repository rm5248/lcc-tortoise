/*
 * cdi.h
 *
 *  Created on: Oct 23, 2025
 *      Author: robert
 */

#ifndef LCC_SERVO16_PLUS_SRC_CDI_H_
#define LCC_SERVO16_PLUS_SRC_CDI_H_

const char* cdi = "<?xml version='1.0'?> \
<cdi xmlns:xsi='http://www.w3.org/2001/XMLSchema-instance' xsi:noNamespaceSchemaLocation='http://openlcb.org/schema/cdi/1/1/cdi.xsd'> \
<identification> \
<manufacturer>Snowball Creek Electronics</manufacturer> \
<model>Servo 16 Plus</model> \
<hardwareVersion>0</hardwareVersion> \
<softwareVersion>0</softwareVersion> \
</identification> \
<acdi/> \
<segment space='251'> \
<name>Node ID</name> \
<group> \
<name>Your name and description for this node</name> \
<string size='63'> \
<name>Node Name</name> \
</string> \
<string size='64' offset='1'> \
<name>Node Description</name> \
</string> \
</group> \
</segment> \
<segment space='253'> \
<name>PCA9685 Board Configuration</name> \
<group replication='4'> \
<repname>PCA9685 Board </repname> \
<int size='1'> \
<name>Board address</name> \
</int> \
<int size='1'> \
<name>Board Type</name> \
<description>Select what this board is controlling(servos or LEDs).  Requires reboot to take effect</description> \
<map> \
<relation> \
<property>0</property> \
<value>Servo Control</value> \
</relation> \
<relation> \
<property>1</property> \
<value>LED Control</value> \
</relation> \
<relation> \
<property>2</property> \
<value>Signal LED Control</value> \
</relation> \
</map> \
</int> \
<!-- thirty bytes of buffer --> \
<group offset='30'/> \
</group> \
</segment> \
<segment space='250'> \
<name>Servo Configuration</name> \
<group replication='4'> \
<repname>PCA9685 Board </repname> \
<group replication='16'> \
<name>OUT</name> \
<repname>Output </repname> \
<string size='32'> \
<name>Output Name</name> \
<description>What this servo output is for(optional)</description> \
</string> \
<int size='1'> \
<name>Servo Speed.  1 = slowest, 5 = fastest</name> \
<min>1</min> \
<max>5</max> \
</int> \
<int size='1'> \
<name>Default Setting</name> \
<description>Select which of the 6 event inputs will be the 'default' state of this output</description> \
<map> \
<relation> \
<property>0</property> \
<value>Event Input 1</value> \
</relation> \
<relation> \
<property>1</property> \
<value>Event Input 2</value> \
</relation> \
<relation> \
<property>2</property> \
<value>Event Input 3</value> \
</relation> \
<relation> \
<property>3</property> \
<value>Event Input 4</value> \
</relation> \
<relation> \
<property>4</property> \
<value>Event Input 5</value> \
</relation> \
<relation> \
<property>5</property> \
<value>Event Input 6</value> \
</relation> \
</map> \
</int> \
<!-- 30 reserved bytes --> \
<group offset='30'/> \
<group replication='6'> \
<name>Event Inputs(Consumers)</name> \
<repname>Input </repname> \
<eventid> \
<name>EventID</name> \
<description>Event ID that will be consumed to set output to the given value</description> \
</eventid> \
<int size='2'> \
<name>Servo Position</name> \
<description>When this event is consumed, the servo will move to the given position</description> \
<min>1000</min> \
<max>2000</max> \
</int> \
<!-- TODO servo actions?  move, wig-wag, etc? --> \
<!-- 14 reserved bytes --> \
<group offset='14'/> \
</group> \
</group> \
</group> \
</segment> \
<segment space='249'> \
<name>LED Configuration</name> \
<group replication='4'> \
<repname>PCA9685 Board </repname> \
<group replication='16'> \
<name>OUT</name> \
<repname>Output </repname> \
<string size='32'> \
<name>Output Name</name> \
<description>What this LED is for(optional)</description> \
</string> \
<int size='1'> \
<name>Default Setting</name> \
<description>Select which of the 6 event inputs will be the 'default' state of this output</description> \
<map> \
<relation> \
<property>0</property> \
<value>Event Input 1</value> \
</relation> \
<relation> \
<property>1</property> \
<value>Event Input 2</value> \
</relation> \
<relation> \
<property>2</property> \
<value>Event Input 3</value> \
</relation> \
<relation> \
<property>3</property> \
<value>Event Input 4</value> \
</relation> \
<relation> \
<property>4</property> \
<value>Event Input 5</value> \
</relation> \
<relation> \
<property>5</property> \
<value>Event Input 6</value> \
</relation> \
</map> \
</int> \
<!-- 31 reserved bytes --> \
<group offset='31'/> \
<group replication='6'> \
<name>Event Inputs(Consumers)</name> \
<repname>Input </repname> \
<eventid> \
<name>EventID</name> \
<description>Event ID that will be consumed to set the LED to the given value</description> \
</eventid> \
<int size='2'> \
<name>Argument 1</name> \
<description>First LED argument(see manual)</description> \
</int> \
<int size='2'> \
<name>Argument 2</name> \
<description>Second LED argument(see manual)</description> \
</int> \
<int size='1'> \
<name>LED state</name> \
<description>When this event is consumed, the LED will go to this given state</description> \
<map> \
<relation> \
<property>0</property> \
<value>Off</value> \
</relation> \
<relation> \
<property>1</property> \
<value>Steady on</value> \
</relation> \
<relation> \
<property>2</property> \
<value>Pulse Slow</value> \
</relation> \
<relation> \
<property>3</property> \
<value>Pulse Medium</value> \
</relation> \
<relation> \
<property>4</property> \
<value>Pulse Fast</value> \
</relation> \
<relation> \
<property>5</property> \
<value>Fade Up</value> \
</relation> \
<relation> \
<property>6</property> \
<value>Fade Down</value> \
</relation> \
</map> \
</int> \
<!-- 11 reserved bytes --> \
<group offset='11'/> \
</group> \
</group> \
</group> \
</segment> \
<segment space='248'> \
<name>Signal LED Configuration</name> \
<group replication='4'> \
<repname>PCA9685 Board </repname> \
<group replication='4'> \
<name>OUT</name> \
<repname>Output </repname> \
<string size='32'> \
<name>Output Bank Name</name> \
<description>What this bank is for(optional)</description> \
</string> \
<int size='1'> \
<name>Lamp Fade settings</name> \
<description>How the LED should behave when changing the state</description> \
<map> \
<relation> \
<property>0</property> \
<value>Instant on-off</value> \
</relation> \
<relation> \
<property>1</property> \
<value>Slow Fade</value> \
</relation> \
</map> \
</int> \
<!-- 31 reserved bytes --> \
<group offset='31'/> \
<group replication='6'> \
<name>Rule</name> \
<repname>Rule </repname> \
<int size='1'> \
<name>Rule Name</name> \
<description>What this rule is for.  This is for documentation purposes and does not affect operation of the output.</description> \
<map> \
<relation> \
<property>0</property> \
<value>0-Stop</value> \
</relation> \
<relation> \
<property>1</property> \
<value>1-Take Siding</value> \
</relation> \
<relation> \
<property>2</property> \
<value>2-Stop Orders</value> \
</relation> \
<relation> \
<property>3</property> \
<value>3-Stop Proceed</value> \
</relation> \
<relation> \
<property>4</property> \
<value>4-Restricting</value> \
</relation> \
<relation> \
<property>5</property> \
<value>5-Permissive</value> \
</relation> \
<relation> \
<property>6</property> \
<value>6-Slow Approach</value> \
</relation> \
<relation> \
<property>7</property> \
<value>7-Slow</value> \
</relation> \
<relation> \
<property>8</property> \
<value>8-Slow-Medium</value> \
</relation> \
<relation> \
<property>9</property> \
<value>9-Slow-Limited</value> \
</relation> \
<relation> \
<property>10</property> \
<value>10-Slow-Clear</value> \
</relation> \
<relation> \
<property>11</property> \
<value>11-Medium-Approach</value> \
</relation> \
<relation> \
<property>12</property> \
<value>12-Medium-Slow</value> \
</relation> \
<relation> \
<property>13</property> \
<value>13-Medium</value> \
</relation> \
<relation> \
<property>14</property> \
<value>14-Medium-Limited</value> \
</relation> \
<relation> \
<property>15</property> \
<value>15-Medium-Clear</value> \
</relation> \
<relation> \
<property>16</property> \
<value>16-Limited-Approach</value> \
</relation> \
<relation> \
<property>17</property> \
<value>17-Limited-Slow</value> \
</relation> \
<relation> \
<property>18</property> \
<value>18-Limited-Medium</value> \
</relation> \
<relation> \
<property>19</property> \
<value>19-Limited</value> \
</relation> \
<relation> \
<property>20</property> \
<value>20-Limited-Clear</value> \
</relation> \
<relation> \
<property>21</property> \
<value>21-Approach</value> \
</relation> \
<relation> \
<property>22</property> \
<value>22-Advance-Approach</value> \
</relation> \
<relation> \
<property>23</property> \
<value>23-Approach-Slow</value> \
</relation> \
<relation> \
<property>24</property> \
<value>24-Advance-Approach-Slow</value> \
</relation> \
<relation> \
<property>25</property> \
<value>25-Approach-Medium</value> \
</relation> \
<relation> \
<property>26</property> \
<value>26-Advance-Approach-Medium</value> \
</relation> \
<relation> \
<property>27</property> \
<value>27-Approach-Limited</value> \
</relation> \
<relation> \
<property>28</property> \
<value>28-Advance-Approach-Limited</value> \
</relation> \
<relation> \
<property>29</property> \
<value>29-Clear</value> \
</relation> \
<relation> \
<property>30</property> \
<value>30-Cab-Speed</value> \
</relation> \
<relation> \
<property>31</property> \
<value>31-Dark</value> \
</relation> \
</map> \
</int> \
<int size='1'> \
<name>Output 1 Usage</name> \
<map> \
<relation> \
<property>0</property> \
<value>Unused</value> \
</relation> \
<relation> \
<property>1</property> \
<value>Lit</value> \
</relation> \
</map> \
</int> \
<int size='1'> \
<name>Output 2 Usage</name> \
<map> \
<relation> \
<property>0</property> \
<value>Unused</value> \
</relation> \
<relation> \
<property>1</property> \
<value>Lit</value> \
</relation> \
</map> \
</int> \
<int size='1'> \
<name>Output 3 Usage</name> \
<map> \
<relation> \
<property>0</property> \
<value>Unused</value> \
</relation> \
<relation> \
<property>1</property> \
<value>Lit</value> \
</relation> \
</map> \
</int> \
<int size='1'> \
<name>Output 4 Usage</name> \
<map> \
<relation> \
<property>0</property> \
<value>Unused</value> \
</relation> \
<relation> \
<property>1</property> \
<value>Lit</value> \
</relation> \
</map> \
</int> \
<!-- 3 reserved bytes --> \
<group offset='3'/> \
<eventid> \
<name>Set Aspect</name> \
<description>Event ID that will be consumed to set the aspect</description> \
</eventid> \
<eventid> \
<name>Aspect is Set</name> \
<description>Event ID that will be produced to indicate that this aspect has just been set</description> \
</eventid> \
<eventid> \
<name>Aspect is Cleared</name> \
<description>Event ID that will be produced to indicate that this aspect has just been cleared</description> \
</eventid> \
</group> \
</group> \
</group> \
</segment> \
<!-- \
	<segment space='250'> \
		<name>Global Config</name> \
	</segment> \
 \
	<segment space='249'> \
		<name>Firmware Versions</name> \
		<group> \
			<name>Primary version</name> \
			<int size='1'> \
				<name>Major</name> \
			</int> \
			<int size='1'> \
				<name>Minor</name> \
			</int> \
			<int size='2'> \
				<name>Revision</name> \
			</int> \
			<int size='4'> \
				<name>Build Number</name> \
			</int> \
		</group> \
		<group> \
			<name>Secondary version</name> \
			<int size='1'> \
				<name>Major</name> \
			</int> \
			<int size='1'> \
				<name>Minor</name> \
			</int> \
			<int size='2'> \
				<name>Revision</name> \
			</int> \
			<int size='4'> \
				<name>Build Number</name> \
			</int> \
		</group> \
	</segment> \
--> \
<segment space='247'> \
<name>Power information</name> \
<int size='4'> \
<name>Output Voltage(mv)</name> \
</int> \
<int size='4'> \
<name>Input Voltage(mv)</name> \
<description>Input voltage to the unit.  Depending on board configuration, comes from the LCC bus or the barrel connector</description> \
</int> \
<int size='4'> \
<name>Current (ma)</name> \
<description>How much current is being used by the unit</description> \
</int> \
</segment> \
</cdi>";

#endif /* LCC_SERVO16_PLUS_SRC_CDI_H_ */
